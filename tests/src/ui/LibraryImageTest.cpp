// Portions Copyright 2026 The Hollycast Authors
#include "gtest/gtest.h"
#include "emulator.h"
#include "hw/mem/addrspace.h"
#include "hw/sh4/sh4_mem.h"
#include "ui/gui.h"
#include "ui/gui_util.h"
#include "ui/gui_menu.h"
#include "ui/imgui_driver.h"
#include "imgui.h"
#include <stb_image_write.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>
#include <unordered_map>

namespace {
class ImageTestDriver : public ImGuiDriver
{
public:
	ImageTestDriver() : ImGuiDriver(false) {}
	struct Image { ImTextureID id; size_t bytes; u8 red; bool nearest; };
	std::unordered_map<std::string, Image> images;
	std::thread::id owner = std::this_thread::get_id();
	ImTextureID nextId = 1;
	void newFrame() override {}
	void renderDrawData(ImDrawData*, bool) override {}
	void present() override {}
	ImTextureID getTexture(const std::string& name) override {
		const auto it = images.find(name);
		return it == images.end() ? ImTextureID{} : it->second.id;
	}
	ImTextureID updateTexture(const std::string& name, const u8* pixels, int width, int height, bool nearest) override {
		EXPECT_EQ(owner, std::this_thread::get_id());
		const ImTextureID id = nextId++;
		images[name] = {id, static_cast<size_t>(width) * height * 4, pixels[0], nearest};
		return id;
	}
	void deleteTexture(const std::string& name) override {
		EXPECT_EQ(owner, std::this_thread::get_id());
		images.erase(name);
	}
};
}

class LibraryImageTest : public ::testing::Test
{
protected:
	void SetUp() override {
		previousContext = ImGui::GetCurrentContext();
		ImGui::CreateContext();
		auto& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = ImVec2(800, 600);
		previousDriver = std::move(imguiDriver);
		auto driver = std::make_unique<ImageTestDriver>();
		gpu = driver.get();
		imguiDriver = std::move(driver);
		unsigned char* data;
		int width, height;
		io.Fonts->GetTexDataAsRGBA32(&data, &width, &height);
		ImguiFileTexture::invalidateFileImages();
		nextFrame();
		directory = std::filesystem::temp_directory_path()
				/ ("hollycast-images-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		std::filesystem::create_directories(directory);
	}
	void TearDown() override {
		ImguiFileTexture::stopImageLoader();
		ImguiFileTexture::resetLoadCount();
		ImguiFileTexture::clearThemeImageFailures();
		imguiDriver = std::move(previousDriver);
		ImGui::DestroyContext();
		ImGui::SetCurrentContext(previousContext);
		std::filesystem::remove_all(directory);
	}
	void nextFrame() {
		ImGui::NewFrame();
		ImGui::EndFrame();
		ImguiFileTexture::resetLoadCount();
	}
	std::string writeImage(const char* name, u8 red = 20, int width = 32, int height = 16) {
		const std::string path = (directory / name).string();
		std::vector<u8> pixels(static_cast<size_t>(width) * height * 4, red);
		EXPECT_NE(0, stbi_write_png(path.c_str(), width, height, 4, pixels.data(), width * 4));
		return path;
	}
	ImTextureID waitForImage(ImguiFileTexture image, const std::string& keepHot = {}) {
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		do {
			if (!keepHot.empty()) ImguiFileTexture(keepHot).getId();
			if (const auto id = image.getId()) return id;
			nextFrame();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		} while (std::chrono::steady_clock::now() < deadline);
		ADD_FAILURE() << "Image did not become available";
		return {};
	}
	ImGuiContext* previousContext;
	std::unique_ptr<ImGuiDriver> previousDriver;
	ImageTestDriver* gpu;
	std::filesystem::path directory;
};

TEST_F(LibraryImageTest, ReadsAsynchronouslyAndUploadsOnTheUiThread)
{
	const auto path = writeImage("cover.png");
	ImguiFileTexture image(path);
	EXPECT_EQ(ImTextureID{}, image.getId());
	EXPECT_TRUE(gpu->images.empty());
	const auto id = waitForImage(image);
	ASSERT_NE(ImTextureID{}, id);
	EXPECT_FLOAT_EQ(2.f, image.getAspectRatio());
	EXPECT_EQ(id, image.getId());
	EXPECT_EQ(1u, gpu->images.size());
}

TEST_F(LibraryImageTest, RefreshDiscardsPendingPixelsAndReplacesTheSamePath)
{
	const auto path = writeImage("cover.png", 20);
	ImguiFileTexture(path).getId();
	ImguiFileTexture::invalidateFileImages();
	nextFrame();
	// Loading a second image on the serial worker proves the stale read has
	// finished, so Windows can reopen the original file for writing.
	const auto next = writeImage("next.png");
	ASSERT_NE(ImTextureID{}, waitForImage(ImguiFileTexture(next)));
	EXPECT_EQ(0u, gpu->images.count(path));
	writeImage("cover.png", 80);
	waitForImage(ImguiFileTexture(path));
	ASSERT_EQ(2u, gpu->images.size());
	EXPECT_EQ(80, gpu->images.at(path).red);
	writeImage("cover.png", 100, 16, 32);
	ImguiFileTexture::invalidateFileImages();
	nextFrame();
	waitForImage(ImguiFileTexture(path));
	EXPECT_EQ(100, gpu->images.at(path).red);
	EXPECT_FLOAT_EQ(0.5f, ImguiFileTexture(path).getAspectRatio());
}

TEST_F(LibraryImageTest, MissingArtworkRetriesAfterItIsPublishedWithoutARefresh)
{
	const auto missing = (directory / "new.png").string();
	ImguiFileTexture(missing).getId();
	const auto available = writeImage("other.png");
	ASSERT_NE(ImTextureID{}, waitForImage(ImguiFileTexture(available)));
	writeImage("new.png", 42);
	ASSERT_NE(ImTextureID{}, waitForImage(ImguiFileTexture(missing)));
	EXPECT_EQ(42, gpu->images.at(missing).red);
}

TEST_F(LibraryImageTest, BudgetEvictsOldImagesButKeepsVisibleImagesAndReloadsEvictions)
{
	const auto hot = writeImage("hot.png", 20, 2048, 1024);
	ASSERT_NE(ImTextureID{}, waitForImage(ImguiFileTexture(hot)));
	const auto originalHot = gpu->getTexture(hot);
	for (int i = 0; i < 40; ++i)
	{
		const auto path = (directory / (std::to_string(i) + ".png")).string();
		std::filesystem::copy_file(hot, path);
		ASSERT_NE(ImTextureID{}, waitForImage(ImguiFileTexture(path), hot));
	}
	for (int i = 0; i < 4; ++i) { ImguiFileTexture(hot).getId(); nextFrame(); }
	size_t bytes = 0;
	for (const auto& image : gpu->images) bytes += image.second.bytes;
	EXPECT_LE(bytes, 256u * 1024 * 1024);
	EXPECT_EQ(originalHot, gpu->getTexture(hot));
	const auto evicted = (directory / "0.png").string();
	EXPECT_EQ(ImTextureID{}, gpu->getTexture(evicted));
	EXPECT_NE(ImTextureID{}, waitForImage(ImguiFileTexture(evicted), hot));
}

TEST_F(LibraryImageTest, PixelArtworkKeepsItsOwnTextureAndSampling)
{
	const auto path = writeImage("cover.png");
	ImguiFileTexture original(path), pixel(path, true);
	themes::PixelArt style;
	style.resolution = 16;
	style.levels = 4;
	pixel.setPixelArt(style);
	const auto plainId = waitForImage(original);
	const auto pixelId = waitForImage(pixel);
	EXPECT_NE(plainId, pixelId);
	EXPECT_EQ(2u, gpu->images.size());
	for (const auto& image : gpu->images)
		if (image.second.id == pixelId) EXPECT_TRUE(image.second.nearest);
}

class SavePreviewTest : public LibraryImageTest
{
protected:
	std::string oldData = get_writable_data_path("");
	std::string oldName = settings.content.fileName;
	std::string oldPath = settings.content.path;
	int oldSlot = config::SavestateSlot;
	GuiState oldGui = gui_state;
	std::vector<std::string> oldFolders = config::SavestatePath.get();
	float oldScale = settings.display.uiScale;

	void SetUp() override
	{
		LibraryImageTest::SetUp();
		set_user_data_dir(directory.string());
		config::SavestatePath = std::vector<std::string>{};
		settings.content.fileName = "preview.gdi";
		settings.content.path = (directory / settings.content.fileName).string();
		settings.display.uiScale = 1;
	}
	void TearDown() override
	{
		if (gui_state != oldGui)
			gui_setState(oldGui);
		config::SavestateSlot = oldSlot;
		settings.content.path = oldPath;
		set_user_data_dir(oldData);
		config::SavestatePath = oldFolders;
		settings.content.fileName = oldName;
		settings.display.uiScale = oldScale;
		LibraryImageTest::TearDown();
	}

	void writeState(int slot, int red, bool backup = false)
	{
		std::vector<u8> png;
		if (red >= 0)
		{
			// Alternating stripes make unfiltered decimation visible.
			std::vector<u8> pixels(72 * 72 * 4, 255);
			for (int i = 0; i < 72 * 72; ++i)
				pixels[i * 4] = red + (i % 2) * 2;
			auto append = [](void* context, void* data, int count) {
				auto& bytes = *static_cast<std::vector<u8>*>(context);
				auto* start = static_cast<u8*>(data);
				bytes.insert(bytes.end(), start, start + count);
			};
			ASSERT_NE(0, stbi_write_png_to_func(append, &png, 72, 72, 4, pixels.data(), 72 * 4));
		}
		std::ofstream out(hostfs::getSavestatePath(slot, true, backup), std::ios::binary);
		const u64 date = 1234;
		const u32 version = 1, size = static_cast<u32>(png.size());
		out.write("FLYSAVE1", 8);
		out.write(reinterpret_cast<const char*>(&date), sizeof(date));
		out.write(reinterpret_cast<const char*>(&version), sizeof(version));
		out.write(reinterpret_cast<const char*>(&size), sizeof(size));
		if (!png.empty())
			out.write(reinterpret_cast<const char*>(png.data()), png.size());
		ASSERT_TRUE(out.good());
	}

	ImGuiID drawMenu(bool saving = true)
	{
		ImGui::NewFrame();
		ImGui::SetNextWindowSize(ImVec2(640, 480));
		ImGui::Begin("Slots");
		render_save_state_slots(saving);
		const ImGuiID id = ImGui::GetItemID();
		ImGui::End();
		ImGui::Render();
		return id;
	}
};

TEST_F(SavePreviewTest, UsesDisplayPixelsAndRefreshesOnReopenOrRendererReset)
{
	writeState(0, 40);
	writeState(1, -1);
	drawMenu();
	ASSERT_EQ(1u, gpu->images.size());
	const auto first = gpu->images.at("savestate_0");
	EXPECT_EQ(24 * 24 * 4u, first.bytes);
	EXPECT_EQ(41, first.red);
	writeState(0, 80);
	writeState(1, 90);
	writeState(2, 100);
	drawMenu();
	ASSERT_EQ(1u, gpu->images.size());
	EXPECT_EQ(first.id, gpu->images.at("savestate_0").id);

	nextFrame();
	drawMenu();
	ASSERT_EQ(3u, gpu->images.size());
	EXPECT_EQ(81, gpu->images.at("savestate_0").red);
	gpu->images.clear();
	drawMenu();
	EXPECT_EQ(3u, gpu->images.size());
	ImGui::GetIO().DisplayFramebufferScale = ImVec2(2, 2);
	drawMenu();
	EXPECT_EQ(48 * 48 * 4u, gpu->images.at("savestate_2").bytes);
	settings.content.fileName = "other.gdi";
	drawMenu(false);
	EXPECT_TRUE(gpu->images.empty());
}

TEST_F(SavePreviewTest, BackupPreviewsOnlyAppearWhenLoading)
{
	writeState(0, 40);
	writeState(0, 90, true);
	writeState(1, 120, true);
	drawMenu();
	ASSERT_EQ(1u, gpu->images.size());
	drawMenu(false);
	ASSERT_EQ(3u, gpu->images.size());
	EXPECT_EQ(41, gpu->images.at("savestate_0").red);
	EXPECT_EQ(91, gpu->images.at("savestate_" + std::to_string(NUM_SAVE_SLOTS)).red);
	EXPECT_EQ(121, gpu->images.at("savestate_" + std::to_string(NUM_SAVE_SLOTS + 1)).red);
	drawMenu();
	EXPECT_EQ(1u, gpu->images.size());
}

TEST_F(SavePreviewTest, ClosingTheMenuKeepsTheSelectedBackupPath)
{
	ASSERT_TRUE(addrspace::reserve());
	emu.init();
	emu.dc_reset(true);
	const int last = NUM_SAVE_SLOTS - 1;
	mem_b[0x2000] = 0x31;
	ASSERT_TRUE(dc_savestate(last));
	mem_b[0x2000] = 0x32;
	ASSERT_TRUE(dc_savestate(last));
	mem_b[0x2000] = 0;

	gui_setState(GuiState::Commands);
	// The final row is the backup of the last slot.
	drawMenu(false);
	const auto backup = drawMenu(false);
	ASSERT_NE(0u, backup);
	ImGui::ActivateItemByID(backup);
	drawMenu(false);
	EXPECT_EQ(GuiState::Closed, gui_state);
	EXPECT_EQ(last, config::SavestateSlot.get());
	EXPECT_EQ(0x31, mem_b[0x2000]);
}

TEST_F(SavePreviewTest, SwitchingSlotsDiscardsThePreviousDecode)
{
	writeState(0, 40);
	writeState(1, 90);
	EXPECT_EQ(ImTextureID{}, ImguiStateTexture(0).getId());
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (!ImguiStateTexture(1).getId() && std::chrono::steady_clock::now() < deadline)
	{
		nextFrame();
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	ASSERT_EQ(1u, gpu->images.size());
	const auto image = gpu->images.at(hostfs::getSavestatePath(1, false));
	EXPECT_EQ(90, image.red);
	EXPECT_EQ(72 * 72 * 4u, image.bytes);
	ImguiStateTexture(1).invalidate();
	EXPECT_TRUE(gpu->images.empty());
}
