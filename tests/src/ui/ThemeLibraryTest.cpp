// Portions Copyright 2026 The Hollycast Authors
#include "gtest/gtest.h"
#include "ui/theme_library.h"
#include "ui/gui_util.h"
#include "ui/imgui_driver.h"
#include "ui/theme.h"
#include "imgui.h"
#include <stb_image_write.h>
#include "imgui_internal.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <chrono>
#include <filesystem>
#include <cmath>
#include <memory>
#include <string>
#include <utility>

class ThemeLibraryTest : public ::testing::Test
{
protected:
	void SetUp() override
	{
		previousUiScale = settings.display.uiScale;
		previousGeneralScale = config::UIScaling.get();
		previous = ImGui::GetCurrentContext();
		ImGui::CreateContext();
		auto& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = ImVec2(800, 600);
		io.DeltaTime = 1.0f / 60.0f;
		unsigned char* pixels;
		int width, height;
		io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
		baselineStyle = ImGui::GetStyle();
		LibraryUiScope::setBaseStyle(baselineStyle);
	}
	void TearDown() override
	{
		if (!artworkRoot.empty())
		{
			std::error_code ec;
			std::filesystem::remove_all(artworkRoot, ec);
		}
		ImGui::DestroyContext();
		ImGui::SetCurrentContext(previous);
		settings.display.uiScale = previousUiScale;
		config::UIScaling = previousGeneralScale;
	}
	int renderFrame(ImVec2 mouse, bool down, const std::function<void()>& emptyBrowser = {})
	{
		auto& io = ImGui::GetIO();
		// This harness feeds legacy pointer fields directly. Touch tests set
		// MouseSource too; AddMouseSourceEvent only tags future queued events.
		io.MousePos = mouse;
		io.MouseDown[0] = down;
		ImGui::NewFrame();
		std::optional<LibraryUiScope> libraryUi;
		if (useLibraryUi)
			libraryUi.emplace(1.f);
		ImGui::SetNextWindowPos(ImVec2(0, 0));
		ImGui::SetNextWindowSize(windowSize);
		ImGui::Begin("Theme Library");
		canvasOrigin = ImGui::GetCursorScreenPos();
		canvasSize = ImGui::GetContentRegionAvail();
		bounds.resize(items.size());
		itemIds.assign(items.size(), 0);
		browserWindow = nullptr;
		const int result = themes::renderLibrary(layout, {}, items, [&](size_t index) {
			const auto min = ImGui::GetItemRectMin();
			const auto max = ImGui::GetItemRectMax();
			bounds[index] = ImVec4(min.x, min.y, max.x, max.y);
			const auto& browserVertices = ImGui::GetWindowDrawList()->VtxBuffer;
			browserMesh.assign(browserVertices.begin(), browserVertices.end());
			itemIds[index] = ImGui::GetItemID();
			browserWindow = ImGui::GetCurrentWindow();
			browserFontSize = ImGui::GetFontSize();
			const ImRect viewport = ImGui::GetCurrentWindow()->InnerRect;
			browserViewport = ImVec4(viewport.Min.x, viewport.Min.y, viewport.Max.x, viewport.Max.y);
		}, std::nullopt, iconScale, stateLayoutId, favouriteHandler, {}, pulledItemId, emptyBrowser, &launchMode, saveThumbnailHandler, libraryActions, pageContent);
		const auto& vertices = ImGui::GetWindowDrawList()->VtxBuffer;
		backgroundMesh.assign(vertices.begin(), vertices.end());
		overlayMesh.clear();
		const ImGuiID overlayId = ImGui::GetCurrentWindow()->GetID("##themeLibraryOverlay");
		for (ImGuiWindow* child : ImGui::GetCurrentWindow()->DC.ChildWindows)
			if (child->ChildId == overlayId)
				overlayMesh.assign(child->DrawList->VtxBuffer.begin(), child->DrawList->VtxBuffer.end());
		backgroundVertices = std::count_if(backgroundMesh.begin(), backgroundMesh.end(), [](const ImDrawVert& vertex) {
			return vertex.col == IM_COL32(0xe1, 0x5a, 0x77, 0xff);
		});
		ImGui::End();
		libraryUi.reset();
		ImGui::EndFrame();
		return result;
	}
	ImGuiContext* previous = nullptr;
	themes::Layout layout;
	std::vector<themes::LibraryItem> items{{"first", "First", {}, {}}, {"second", "Second", {}, {}}};
	std::vector<ImVec4> bounds;
	std::vector<ImGuiID> itemIds;
	size_t backgroundVertices = 0;
	std::vector<ImDrawVert> backgroundMesh, browserMesh;
	std::vector<ImDrawVert> overlayMesh;
	float iconScale = 1.f;
	float browserFontSize = 0.f;
	std::string pulledItemId;
	std::filesystem::path artworkRoot;
	bool useLibraryUi = false;
	float previousUiScale;
	int previousGeneralScale;
	ImGuiStyle baselineStyle;
	ImVec4 browserViewport;
	ImGuiWindow* browserWindow = nullptr;
	ImVec2 windowSize{500, 400};
	ImVec2 canvasOrigin, canvasSize;
	std::string stateLayoutId;
	std::function<void(size_t)> favouriteHandler;
	themes::LibraryLaunch launchMode = themes::LibraryLaunch::Default;
	std::function<ImTextureID(size_t)> saveThumbnailHandler;
	themes::LibraryActions libraryActions;
	std::function<void()> pageContent;
};

TEST_F(ThemeLibraryTest, NativePageContentKeepsThemedNavigationAndDoesNotDrawOrLaunchGameTiles)
{
	layout.id = "network-page";
	layout.screen = "dcnet";
	layout.toolbar = "hidden";
	layout.browser = {.05f, .2f, .9f, .75f};
	layout.spacing = 12;
	layout.attract.idleSeconds = 1;
	themes::Element button;
	button.type = "button"; button.action = "allGames"; button.text = "All Games";
	button.rect = {.1f, .05f, .3f, .1f};
	layout.elements = {button};
	int contentFrames = 0;
	pageContent = [&] {
		++contentFrames;
		EXPECT_GT(ImGui::GetStyle().WindowPadding.x, 0.f);
		EXPECT_GT(ImGui::GetStyle().ItemSpacing.y, 0.f);
		ImGui::Button("DCnet control");
	};
	std::string action;
	libraryActions.dispatch = [&](const std::string& value) { action = value; };
	renderFrame(ImVec2(-1, -1), false);
	const ImVec2 point = canvasOrigin + ImVec2(canvasSize.x * .25f, canvasSize.y * .1f);
	renderFrame(point, false); renderFrame(point, true);
	EXPECT_EQ(renderFrame(point, false), -1);
	EXPECT_EQ(action, "allGames");
	EXPECT_GT(contentFrames, 0);
	EXPECT_TRUE(std::all_of(itemIds.begin(), itemIds.end(), [](ImGuiID id) { return id == 0; }));
	EXPECT_EQ(launchMode, themes::LibraryLaunch::Default);
}

TEST_F(ThemeLibraryTest, LibraryNavigationRemainsUsableWhenTheFilteredViewIsEmpty)
{
	layout.id = "empty-view-navigation";
	layout.toolbar = "hidden";
	layout.browser = {0, .3f, 1, .7f};
	themes::Element button;
	button.type = "button"; button.action = "allGames"; button.text = "All Games";
	button.rect = {.1f, .05f, .3f, .1f};
	layout.elements = {button};
	items.clear();
	std::vector<std::string> actions;
	libraryActions.dispatch = [&](const std::string& action) { actions.push_back(action); };
	for (const char* action : {"allGames", "dcnet"})
	{
		SCOPED_TRACE(action);
		layout.elements[0].action = action;
		actions.clear();
		renderFrame(ImVec2(-1, -1), false);
		const ImVec2 point = canvasOrigin + ImVec2(canvasSize.x * .25f, canvasSize.y * .1f);
		renderFrame(point, false); renderFrame(point, true);
		EXPECT_EQ(renderFrame(point, false), -1);
		ASSERT_EQ(actions.size(), 1u);
		EXPECT_EQ(actions.front(), action);
	}
}

TEST_F(ThemeLibraryTest, ExplicitSaveActionsKeepTheirLaunchIntentAndDisableUnavailableResume)
{
	layout.id = "explicit-save-launch";
	layout.browser = {0, 0, .6f, 1};
	themes::Element button;
	button.type = "button"; button.action = "resume"; button.text = "Resume";
	button.rect = {.65f, .1f, .3f, .15f};
	layout.elements = {button};
	renderFrame(ImVec2(-1, -1), false);
	const ImVec2 point = canvasOrigin + ImVec2(canvasSize.x * .8f, canvasSize.y * .175f);
	const auto click = [&] {
		renderFrame(point, false); renderFrame(point, true); return renderFrame(point, false);
	};
	EXPECT_EQ(click(), -1);
	items[0].canResume = true;
	EXPECT_EQ(click(), 0);
	EXPECT_EQ(launchMode, themes::LibraryLaunch::Resume);
	layout.elements[0].action = "startFresh";
	items[0].canResume = false;
	EXPECT_EQ(click(), 0);
	EXPECT_EQ(launchMode, themes::LibraryLaunch::Fresh);
	items[0].isGame = false;
	EXPECT_EQ(click(), -1);
}

TEST_F(ThemeLibraryTest, SavePreviewOnlyRequestsTheSelectedAvailableState)
{
	layout.id = "selected-save-preview";
	layout.browser = {0, 0, 1, .6f}; layout.columns = 2;
	layout.pagedGrid.rows = 1; layout.activation = "doubleClick";
	themes::Element preview;
	preview.type = "artwork"; preview.source = "savestate"; preview.rect = {.1f, .7f, .3f, .2f};
	layout.elements = {preview};
	items[1].canResume = true;
	std::vector<size_t> requests;
	saveThumbnailHandler = [&](size_t index) { requests.push_back(index); return ImTextureID{}; };
	renderFrame(ImVec2(-1, -1), false);
	EXPECT_TRUE(requests.empty());
	const auto box = bounds[1];
	const ImVec2 second((box.x + box.z) * .5f, (box.y + box.w) * .5f);
	renderFrame(second, false); renderFrame(second, true); renderFrame(second, false);
	ASSERT_FALSE(requests.empty());
	EXPECT_TRUE(std::all_of(requests.begin(), requests.end(), [](size_t index) { return index == 1; }));
	requests.clear(); items[1].canResume = false;
	renderFrame(ImVec2(-1, -1), false);
	EXPECT_TRUE(requests.empty());
}

TEST_F(ThemeLibraryTest, EnlargedCoverRowReservesSpaceWithoutOverlappingOrLeavingTheViewport)
{
	layout.id = "enlarged-cover-row";
	layout.browser = {0, 0, 1, .7f}; layout.columns = 3;
	layout.pagedGrid.rows = 1; layout.pagedGrid.selectedScale = 1.4f;
	layout.minItemWidth = 32; layout.showTitles = false;
	items.push_back({"third", "Third", {}, {}});
	renderFrame(ImVec2(-1, -1), false);
	EXPECT_GT(bounds[0].z - bounds[0].x, (bounds[1].z - bounds[1].x) * 1.3f);
	for (size_t i = 0; i < bounds.size(); ++i)
	{
		EXPECT_GE(bounds[i].x, browserViewport.x - 1.f);
		EXPECT_LE(bounds[i].z, browserViewport.z + 1.f);
		EXPECT_GE(bounds[i].y, browserViewport.y - 1.f);
		EXPECT_LE(bounds[i].w, browserViewport.w + 1.f);
		if (i) EXPECT_GT(bounds[i].x, bounds[i - 1].z);
	}
}

TEST_F(ThemeLibraryTest, ListBadgesTrackFavouriteStateAndStayInsideTheRow)
{
	layout.id = "list-badges";
	layout.mode = "list";
	layout.browser = {0, 0, 1, 1};
	layout.list.systemBadge = true;
	layout.list.favouriteBadge = true;
	layout.list.favouriteColor = 0xead171ff;
	items[0].metadata["system"] = "Dreamcast";
	items[1].metadata["system"] = "Naomi 2";
	const ImU32 gold = IM_COL32(234, 209, 113, 255);
	const auto goldCount = [&] {
		return std::count_if(browserMesh.begin(), browserMesh.end(), [&](const ImDrawVert& vertex) { return vertex.col == gold; });
	};
	renderFrame(ImVec2(-1, -1), false);
	EXPECT_EQ(goldCount(), 0);
	items[0].favourite = true;
	for (const ImVec2 size : {ImVec2(800, 600), ImVec2(320, 600)})
	{
		windowSize = size;
		renderFrame(ImVec2(-1, -1), false);
		EXPECT_GT(goldCount(), 0);
		for (const auto& vertex : browserMesh)
			if (vertex.col == gold)
			{
				EXPECT_GE(vertex.pos.x, bounds[0].x - 1);
				EXPECT_LE(vertex.pos.x, bounds[0].z + 1);
				EXPECT_GE(vertex.pos.y, bounds[0].y - 1);
				EXPECT_LE(vertex.pos.y, bounds[0].w + 1);
			}
	}
	items[0].favourite = false;
	renderFrame(ImVec2(-1, -1), false);
	EXPECT_EQ(goldCount(), 0);
}

TEST_F(ThemeLibraryTest, ListReleaseYearBadgeRendersWhenItIsTheOnlyListBadge)
{
	layout.id = "list-release-year";
	layout.mode = "list";
	layout.browser = {0, 0, 1, 1};
	layout.list.releaseYear = true;
	layout.textColor = 0x123456ff;
	items.resize(1);
	items[0].metadata["releaseDate"] = "1999-09-09";

	renderFrame(ImVec2(-1, -1), false);

	const ImVec4 row = bounds[0];
	const ImU32 yearText = IM_COL32(0x12, 0x34, 0x56, 0xff);
	const auto yearTextVertices = std::count_if(browserMesh.begin(), browserMesh.end(), [&](const ImDrawVert& vertex) {
		return vertex.col == yearText && vertex.pos.x > (row.x + row.z) * 0.5f
				&& vertex.pos.y >= row.y && vertex.pos.y <= row.w;
	});
	EXPECT_EQ(yearTextVertices, 16);
}

TEST_F(ThemeLibraryTest, ClickSelectedListDoesNotUndoKeyboardNavigationUnderARestingPointer)
{
	layout.id = "click-list-keyboard";
	layout.mode = "list";
	layout.list.selectOnHover = false;
	layout.activation = "doubleClick";
	layout.elements = {{"metadata", {.6f, 0, .4f, .2f}, "title"}};
	items[0].metadata["title"] = "A";
	items[1].metadata["title"] = "BBBB";
	layout.browser = {0, 0, .55f, 1};
	ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
	renderFrame(ImVec2(-1, -1), false);
	const ImVec4 first = bounds[0];
	const ImVec2 pointer((first.x + first.z) / 2, (first.y + first.w) / 2);
	renderFrame(pointer, false);
	renderFrame(pointer, true);
	renderFrame(pointer, false);
	const size_t firstPreviewVertices = overlayMesh.size();
	ASSERT_GT(firstPreviewVertices, 0u);
	ImGui::GetIO().AddKeyEvent(ImGuiKey_DownArrow, true);
	renderFrame(pointer, false);
	ImGui::GetIO().AddKeyEvent(ImGuiKey_DownArrow, false);
	renderFrame(pointer, false);
	renderFrame(pointer, false);
	EXPECT_EQ(GImGui->NavId, itemIds[1]);
	EXPECT_GT(overlayMesh.size(), firstPreviewVertices) << "Keyboard focus must update the active preview before confirmation";
	// Confirm must activate the item reached by keyboard, not the hovered old row.
	ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, true);
	EXPECT_EQ(renderFrame(pointer, false), 1);
}

TEST_F(ThemeLibraryTest, GridWidgetActivatesTheClickedStableItem)
{
	layout.columns = 2;
	layout.itemAspect = 0.8f;
	layout.browser = {0, 0, 1, 1};
	EXPECT_EQ(renderFrame(ImVec2(100, 100), false), -1);
	ASSERT_NE(itemIds[0], 0u);
	ASSERT_NE(itemIds[1], 0u);
	EXPECT_NE(itemIds[0], itemIds[1]);
	const ImGuiID firstItemId = itemIds[0];
	EXPECT_EQ(renderFrame(ImVec2(100, 100), false), -1);
	EXPECT_EQ(itemIds[0], firstItemId);
	EXPECT_EQ(renderFrame(ImVec2(100, 100), true), -1);
	EXPECT_EQ(renderFrame(ImVec2(100, 100), false), 0);
}

TEST_F(ThemeLibraryTest, ListActivatesSecondItemAndPreservesItsFullTitle)
{
	layout.mode = "list";
	items[1].title = "Second ## edition";
	renderFrame(ImVec2(-1, -1), false);
	const ImVec4 rect = bounds[1];
	ASSERT_GT(rect.w - rect.y, 0.f);
	const ImVec2 center((rect.x + rect.z) / 2, (rect.y + rect.w) / 2);
	EXPECT_EQ(renderFrame(center, false), -1);
	EXPECT_EQ(renderFrame(center, true), -1);
	EXPECT_EQ(renderFrame(center, false), 1);
}

TEST_F(ThemeLibraryTest, EmptyLibraryStillRendersWithoutActivating)
{
	items.clear();
	layout.elements.push_back({"text", {0.1f, 0.1f, 0.8f, 0.2f}, {}, "Library is empty", 0xffffffff, 0.04f, 0});
	EXPECT_EQ(renderFrame(ImVec2(-1, -1), false), -1);
}

TEST_F(ThemeLibraryTest, LibraryIconSizeResizesEveryThemeBrowser)
{
	for (const char *mode : {"grid", "list", "rack"})
	{
		layout.id = std::string("scale-") + mode;
		layout.mode = mode;
		layout.columns = 4;
		layout.rowHeight = 0.1f;
		iconScale = 1.f;
		renderFrame(ImVec2(-1, -1), false);
		const float initialWidth = bounds[0].z - bounds[0].x;
		const float initialHeight = bounds[0].w - bounds[0].y;
		iconScale = 2.f;
		renderFrame(ImVec2(-1, -1), false);
		if (layout.mode == "list") EXPECT_GT(bounds[0].w - bounds[0].y, initialHeight);
		else EXPECT_GT(bounds[0].z - bounds[0].x, initialWidth);
	}
}

TEST_F(ThemeLibraryTest, GeneralUiScaleDoesNotChangeLibraryMetricsOrLeakStyle)
{
	useLibraryUi = true;
	layout.mode = "rack";
	layout.browser = {0.025f, 0.1f, 0.55f, 0.88f};
	layout.elements = {{"metadata", {0.62f, 0.5f, 0.35f, 0.2f}, "title", {}, 0xe15a77ff, 0.04f, 0}};
	items[0].metadata["title"] = "Game information";
	std::vector<ImVec4> expectedBounds;
	std::vector<ImDrawVert> expectedDetails;
	for (int generalScale : {50, 100, 200})
	{
		SCOPED_TRACE(generalScale);
		config::UIScaling = generalScale;
		settings.display.uiScale = generalScale / 100.f;
		ImGui::GetStyle() = baselineStyle;
		ImGui::GetStyle().ScaleAllSizes(settings.display.uiScale);
		ImGui::GetStyle().FontSizeBase = 17.f * settings.display.uiScale;
		const ImGuiStyle outsideStyle = ImGui::GetStyle();
		renderFrame(ImVec2(-1, -1), false);
		renderFrame(ImVec2(-1, -1), false);
		if (expectedBounds.empty())
		{
			expectedBounds = bounds;
			expectedDetails = overlayMesh;
			ASSERT_FALSE(expectedDetails.empty());
		}
		else
		{
			for (size_t i = 0; i < bounds.size(); ++i)
			{
				EXPECT_FLOAT_EQ(bounds[i].x, expectedBounds[i].x);
				EXPECT_FLOAT_EQ(bounds[i].y, expectedBounds[i].y);
				EXPECT_FLOAT_EQ(bounds[i].z, expectedBounds[i].z);
				EXPECT_FLOAT_EQ(bounds[i].w, expectedBounds[i].w);
			}
			ASSERT_EQ(overlayMesh.size(), expectedDetails.size());
			for (size_t i = 0; i < overlayMesh.size(); ++i)
			{
				EXPECT_FLOAT_EQ(overlayMesh[i].pos.x, expectedDetails[i].pos.x);
				EXPECT_FLOAT_EQ(overlayMesh[i].pos.y, expectedDetails[i].pos.y);
			}
		}
		EXPECT_FLOAT_EQ(settings.display.uiScale, generalScale / 100.f);
		EXPECT_EQ(config::UIScaling.get(), generalScale);
		EXPECT_FLOAT_EQ(ImGui::GetStyle().WindowPadding.x, outsideStyle.WindowPadding.x);
		EXPECT_FLOAT_EQ(ImGui::GetStyle().FramePadding.y, outsideStyle.FramePadding.y);
		EXPECT_FLOAT_EQ(ImGui::GetStyle().FontSizeBase, outsideStyle.FontSizeBase);
	}
}

TEST_F(ThemeLibraryTest, LibraryScaleChangesBrowserRowsWithoutMovingSelectedGameArtOrText)
{
	useLibraryUi = true;
	layout.mode = "list";
	for (bool onRight : {false, true})
	{
		SCOPED_TRACE(onRight);
		layout.id = onRight ? "details-right" : "details-left";
		layout.browser = {onRight ? 0.02f : 0.6f, 0.02f, onRight ? 0.55f : 0.38f, 0.95f};
		const float x = onRight ? 0.62f : 0.02f;
		layout.elements = {
			{"panel", {x, 0.02f, 0.35f, 0.3f}, {}, {}, 0xe15a77ff, 0, 0},
			{"metadata", {x, 0.36f, 0.35f, 0.3f}, "title", {}, 0x18bc6fff, 0.04f, 0}
		};
		items[0].metadata["title"] = "First game";
		for (auto size : {ImVec2(280, 220), ImVec2(800, 450)})
		{
			windowSize = ImGui::GetIO().DisplaySize = size;
			iconScale = 0.5f;
			renderFrame(ImVec2(-1, -1), false);
			const auto expected = overlayMesh;
			ASSERT_FALSE(expected.empty());
			const float rowHeight = bounds[0].w - bounds[0].y;
			const float smallFontSize = browserFontSize;
			iconScale = 2.f;
			const ImVec2 point(x * canvasSize.x + canvasOrigin.x + 4, canvasOrigin.y + 20);
			renderFrame(point, false);
			ImGui::GetIO().AddMouseWheelEvent(0, -5);
			renderFrame(point, false);
			EXPECT_GT(bounds[0].w - bounds[0].y, rowHeight);
			EXPECT_GT(browserFontSize, smallFontSize);
			ASSERT_EQ(overlayMesh.size(), expected.size());
			for (size_t i = 0; i < expected.size(); ++i)
			{
				EXPECT_FLOAT_EQ(overlayMesh[i].pos.x, expected[i].pos.x);
				EXPECT_FLOAT_EQ(overlayMesh[i].pos.y, expected[i].pos.y);
				EXPECT_LE(overlayMesh[i].pos.y, canvasOrigin.y + canvasSize.y);
			}
		}
	}
}

TEST_F(ThemeLibraryTest, RackCasesFitTheViewportAtEveryLibraryScale)
{
	useLibraryUi = true;
	layout.mode = "rack";
	layout.browser = {0.025f, 0.12f, 0.55f, 0.855f};
	layout.columns = 64;
	layout.itemAspect = 0.045f;
	for (float scale : {0.5f, 1.f, 2.f})
	{
		iconScale = scale;
		renderFrame(ImVec2(-1, -1), false);
		EXPECT_GE(bounds[0].y, browserViewport.y);
		EXPECT_LE(bounds[0].w, browserViewport.w);
		EXPECT_GT(browserViewport.w - bounds[0].w, 20.f);
	}
}

TEST_F(ThemeLibraryTest, OptInDoubleClickPreviewsOnSingleClickAndActivatesOnDoubleClick)
{
	layout.id = "double-click";
	layout.activation = "doubleClick";
	layout.columns = 2;
	renderFrame(ImVec2(-1, -1), false);
	const ImVec4 rect = bounds[1];
	const ImVec2 center((rect.x + rect.z) * 0.5f, (rect.y + rect.w) * 0.5f);
	EXPECT_EQ(renderFrame(center, false), -1);
	EXPECT_EQ(renderFrame(center, true), -1);
	EXPECT_EQ(renderFrame(center, false), -1);
	EXPECT_EQ(renderFrame(center, true), 1);
	EXPECT_EQ(renderFrame(center, false), -1);
}

TEST_F(ThemeLibraryTest, AssetBackedNextAndPlayButtonsNavigateWithoutBlockingTheBrowser)
{
	layout.id = "button-controls";
	layout.activation = "doubleClick";
	layout.browser = {0, 0, 0.6f, 0.8f};
	themes::Element next, play;
	next.type = "button"; next.rect = {0.7f, 0.15f, 0.2f, 0.15f}; next.action = "next";
	next.background = 0; // Empty labels support controls painted into a package image.
	play = next; play.rect.y = 0.5f; play.action = "activate"; play.text = "Play";
	layout.elements = {next, play};
	const ImVec2 away(-1, -1);
	renderFrame(away, false);
	renderFrame(away, false);
	const ImVec2 nextCenter(canvasOrigin.x + canvasSize.x * 0.8f, canvasOrigin.y + canvasSize.y * 0.225f);
	EXPECT_EQ(renderFrame(nextCenter, false), -1);
	EXPECT_EQ(renderFrame(nextCenter, true), -1);
	EXPECT_EQ(renderFrame(nextCenter, false), -1);
	const ImVec2 playCenter(canvasOrigin.x + canvasSize.x * 0.8f, canvasOrigin.y + canvasSize.y * 0.575f);
	renderFrame(playCenter, false);
	EXPECT_EQ(renderFrame(playCenter, true), -1);
	EXPECT_EQ(renderFrame(playCenter, false), 1);
	// The overlapping decorative layer and separate action windows leave tiles clickable.
	const ImVec4 first = bounds[0];
	const ImVec2 tile((first.x + first.z) / 2, (first.y + first.w) / 2);
	renderFrame(tile, false);
	renderFrame(tile, true);
	EXPECT_EQ(renderFrame(tile, false), -1);
	// A row step larger than the library still wraps to a valid item.
	layout.columns = 3;
	layout.minItemWidth = 42;
	layout.elements[0].action = "up";
	renderFrame(nextCenter, false);
	renderFrame(nextCenter, true);
	renderFrame(nextCenter, false);
	renderFrame(playCenter, false);
	renderFrame(playCenter, true);
	EXPECT_EQ(renderFrame(playCenter, false), 1);
}

TEST_F(ThemeLibraryTest, VisibleFavouriteButtonTogglesTheSelectedGameAndKeepsItsWidgetId)
{
	layout.id = "favourite-controls";
	layout.activation = "doubleClick";
	layout.browser = {0, 0, 0.6f, 1};
	items[1].canFavourite = true;
	themes::Element favourite;
	favourite.type = "button"; favourite.action = "favourite";
	favourite.text = "Favourite"; favourite.selectedText = "Favourited";
	favourite.icon = "star"; favourite.selectedIcon = "star-filled";
	favourite.borderColor = 0x91a189ff; favourite.selectedBorderColor = 0x526b4eff;
	favourite.rect = {0.7f, 0.1f, 0.25f, 0.18f};
	layout.elements.push_back(favourite);
	int toggles = 0;
	favouriteHandler = [&](size_t index) { EXPECT_EQ(index, 1u); items[index].favourite = !items[index].favourite; ++toggles; };
	renderFrame(ImVec2(-1, -1), false);
	renderFrame(ImVec2(-1, -1), false);
	const auto second = bounds[1];
	const ImVec2 tile((second.x + second.z) / 2, (second.y + second.w) / 2);
	renderFrame(tile, false);
	renderFrame(tile, true);
	renderFrame(tile, false);
	const ImVec2 control(canvasOrigin.x + canvasSize.x * 0.825f, canvasOrigin.y + canvasSize.y * 0.19f);
	renderFrame(control, false);
	renderFrame(control, true);
	renderFrame(control, false);
	EXPECT_EQ(toggles, 1);
	EXPECT_TRUE(items[1].favourite);
	renderFrame(control, false);
	renderFrame(control, true);
	renderFrame(control, false);
	EXPECT_EQ(toggles, 2);
	EXPECT_FALSE(items[1].favourite);
	items[1].canFavourite = false;
	renderFrame(control, true);
	renderFrame(control, false);
	EXPECT_EQ(toggles, 2);
}

TEST_F(ThemeLibraryTest, ArtworkChoicesSwitchWhenAvailableAndDisableMissingMedia)
{
	layout.id = "artwork-controls";
	layout.mode = "list";
	layout.browser = {0, 0, 0.6f, 1};
	items[0].image = "cover.png";
	items[0].metadata["artwork.screenshot"] = "screenshot.png";
	themes::Element cover;
	cover.type = "button"; cover.action = "artwork"; cover.source = "cover";
	cover.text = "Cover"; cover.background = 0; cover.selectedBackground = 0xab1234ff;
	cover.rect = {0.7f, 0.1f, 0.25f, 0.15f};
	themes::Element screenshot = cover;
	screenshot.source = "screenshot"; screenshot.text = "Screenshot";
	screenshot.rect.y = 0.35f; screenshot.selectedBackground = 0x12ab34ff;
	layout.elements = {cover, screenshot};
	auto hasColor = [](ImU32 wanted) {
		for (auto* window : ImGui::GetCurrentContext()->Windows)
			for (const auto& vertex : window->DrawList->VtxBuffer)
				if (vertex.col == wanted) return true;
		return false;
	};
	const ImVec2 away(-1, -1);
	renderFrame(away, false);
	renderFrame(away, false);
	EXPECT_TRUE(hasColor(IM_COL32(0xab, 0x12, 0x34, 0xff)));
	const ImVec2 control(canvasOrigin.x + canvasSize.x * 0.825f, canvasOrigin.y + canvasSize.y * 0.425f);
	renderFrame(control, false);
	renderFrame(control, true);
	renderFrame(control, false);
	renderFrame(away, false);
	EXPECT_TRUE(hasColor(IM_COL32(0x12, 0xab, 0x34, 0xff)));
	items[0].metadata["artwork.screenshot"].clear();
	renderFrame(away, false);
	EXPECT_TRUE(hasColor(IM_COL32(0xab, 0x12, 0x34, 0xff)));
	renderFrame(control, false);
	renderFrame(control, true);
	renderFrame(control, false);
	renderFrame(away, false);
	EXPECT_TRUE(hasColor(IM_COL32(0xab, 0x12, 0x34, 0xff)));
	EXPECT_FALSE(hasColor(IM_COL32(0x12, 0xab, 0x34, 0xff)));
}

TEST_F(ThemeLibraryTest, ResponsiveFallbackPreservesTheSelectedGame)
{
	layout.id = "wide-state";
	stateLayoutId = layout.id;
	layout.columns = 2;
	layout.activation = "doubleClick";
	const ImVec2 away(-1, -1);
	renderFrame(away, false);
	const ImVec4 second = bounds[1];
	const ImVec2 tile((second.x + second.z) / 2, (second.y + second.w) / 2);
	renderFrame(tile, false);
	renderFrame(tile, true);
	renderFrame(tile, false);
	layout.id = "portrait-state";
	layout.canvasAspect = 0.55f;
	layout.browser = {0, 0, 1, 0.7f};
	themes::Element play;
	play.type = "button"; play.action = "activate"; play.text = "Play";
	play.rect = {0, 0.8f, 1, 0.15f};
	layout.elements.push_back(play);
	renderFrame(away, false);
	renderFrame(away, false);
	const ImVec2 playCenter(canvasOrigin.x + canvasSize.x * 0.5f, canvasOrigin.y + canvasSize.y * 0.875f);
	renderFrame(playCenter, false);
	renderFrame(playCenter, true);
	EXPECT_EQ(renderFrame(playCenter, false), 1);
}

TEST_F(ThemeLibraryTest, NarrowDetailsReflowAndPageLiteralMetadata)
{
	layout.browser = {0, 0, 0.45f, 1};
	themes::Element details;
	details.type = "details";
	details.rect = {0.5f, 0, 0.08f, 0.4f};
	details.fontSize = 0.05f;
	details.fields = {"developer", "publisher", "players", "description"};
	details.columns = 3;
	layout.elements = {details};
	auto& metadata = items[0].metadata;
	metadata["developer"] = metadata["publisher"] = metadata["players"] = "WWW";
	metadata["description"] = "Short###same";
	const ImVec2 away(-1, -1);
	renderFrame(away, false);
	renderFrame(away, false);
	ImGuiWindow* pane = nullptr;
	for (auto* window : GImGui->Windows)
		if (window->Active && std::string(window->Name).find("##details_") != std::string::npos) pane = window;
	ASSERT_NE(pane, nullptr);
	auto& storage = pane->StateStorage;
	EXPECT_LT(storage.GetInt(pane->GetID("fittedColumns")), 3);
	const auto heightKey = pane->GetID("fittedHeight");
	const float shortHeight = storage.GetFloat(heightKey);
	metadata["description"] = std::string(1000, 'A') + "###same";
	renderFrame(away, false);
	EXPECT_GT(storage.GetFloat(heightKey), shortHeight);
	EXPECT_FLOAT_EQ(storage.GetFloat(pane->GetID("fittedFontSize")), 10.f);
	ASSERT_GT(pane->DrawList->VtxBuffer.Size, 0);
	const float firstY = pane->DrawList->VtxBuffer[0].pos.y;
	GImGui->Time += 17.0;
	renderFrame(away, false);
	ASSERT_GT(pane->DrawList->VtxBuffer.Size, 0);
	EXPECT_NE(pane->DrawList->VtxBuffer[0].pos.y, firstY);
	EXPECT_FLOAT_EQ(pane->ScrollMax.y, 0.f);
}

TEST_F(ThemeLibraryTest, LongGameDetailsFitWithoutBlockingTiles)
{
	layout.id = "fixed-details";
	layout.activation = "doubleClick";
	layout.browser = {0, 0, 0.45f, 1};
	themes::Element details;
	details.type = "details"; details.rect = {0.5f, 0, 0.5f, 0.5f};
	details.fields = {"developer", "publisher", "players", "description"}; details.columns = 2;
	layout.elements.push_back(details);
	items[0].metadata["developer"] = "Developer";
	for (int i = 0; i < 100; ++i) items[0].metadata["description"] += "A long game description. ";
	const ImVec2 away(-1, -1);
	renderFrame(away, false);
	renderFrame(away, false);
	ImGuiWindow* detailWindow = nullptr;
	for (auto* window : ImGui::GetCurrentContext()->Windows)
		if (std::string(window->Name).find("##details_") != std::string::npos) detailWindow = window;
	ASSERT_NE(detailWindow, nullptr);
	EXPECT_EQ(detailWindow->Flags & ImGuiWindowFlags_NoInputs, ImGuiWindowFlags_NoInputs);
	EXPECT_FLOAT_EQ(detailWindow->ScrollMax.y, 0.f);
	const ImVec2 detailCenter(detailWindow->Pos.x + detailWindow->Size.x / 2, detailWindow->Pos.y + detailWindow->Size.y / 2);
	renderFrame(detailCenter, false);
	ImGui::GetIO().AddMouseWheelEvent(0, -3);
	renderFrame(detailCenter, false);
	renderFrame(detailCenter, false);
	EXPECT_FLOAT_EQ(detailWindow->Scroll.y, 0.f);
	const auto second = bounds[1];
	const ImVec2 tile((second.x + second.z) / 2, (second.y + second.w) / 2);
	renderFrame(tile, false);
	renderFrame(tile, true);
	renderFrame(tile, false);
	renderFrame(away, false);
	EXPECT_FLOAT_EQ(detailWindow->Scroll.y, 0.f);
}

class ThemeRailTest : public ThemeLibraryTest
{
protected:
	void SetUp() override
	{
		ThemeLibraryTest::SetUp();
		layout.mode = "rail";
		layout.browser = {0, 0, 1, 1};
		layout.rowHeight = 0.1f;
		layout.rail.visible = 2;
		items = {{"a", "A", {}, {}}, {"b", "B", {}, {}}, {"c", "C", {}, {}}, {"d", "D", {}, {}}};
	}
	void settle(ImVec2 mouse = ImVec2(-1, -1), int frames = 60)
	{
		for (int i = 0; i < frames; ++i)
			renderFrame(mouse, false);
	}
	// The selected game is the row the rail has centered.
	int centeredRow() const
	{
		const float center = canvasOrigin.y + canvasSize.y / 2;
		int best = -1;
		float nearest = 1e9f;
		for (size_t i = 0; i < bounds.size(); ++i)
		{
			const float distance = std::fabs((bounds[i].y + bounds[i].w) / 2 - center);
			if (bounds[i].w > bounds[i].y && distance < nearest)
			{
				nearest = distance;
				best = static_cast<int>(i);
			}
		}
		return best;
	}
	ImVec2 rowCenter(int index) const
	{
		return ImVec2((bounds[index].x + bounds[index].z) / 2, (bounds[index].y + bounds[index].w) / 2);
	}
	int overlayVertices() const
	{
		for (ImGuiWindow* window : GImGui->Windows)
			if (std::string(window->Name).find("themeLibraryOverlay") != std::string::npos)
				return window->DrawList->VtxBuffer.Size;
		return -1;
	}
};

TEST_F(ThemeRailTest, SelectedRowSitsAtTheConfiguredHeight)
{
	layout.id = "rail-center";
	layout.rail.center = 0.25f;
	settle();
	const float rowMiddle = (bounds[0].y + bounds[0].w) / 2;
	EXPECT_NEAR(rowMiddle, canvasOrigin.y + canvasSize.y * 0.25f, 2.f);
}

TEST_F(ThemeRailTest, CentersTheSelectionAndIgnoresHover)
{
	layout.id = "rail-hover";
	settle();
	ASSERT_EQ(centeredRow(), 0);
	const ImVec2 next = rowCenter(1);
	settle(next);
	EXPECT_EQ(centeredRow(), 0);
}

TEST_F(ThemeRailTest, PressSelectsAndDoubleClickModeDoesNotLaunch)
{
	layout.id = "rail-press";
	layout.activation = "doubleClick";
	settle();
	const ImVec2 next = rowCenter(1);
	EXPECT_EQ(renderFrame(next, false), -1);
	EXPECT_EQ(renderFrame(next, true), -1);
	EXPECT_EQ(renderFrame(next, false), -1);
	settle();
	EXPECT_EQ(centeredRow(), 1);
}

TEST_F(ThemeRailTest, SingleClickModeLaunchesThePressedRow)
{
	layout.id = "rail-launch";
	settle();
	const ImVec2 next = rowCenter(1);
	EXPECT_EQ(renderFrame(next, false), -1);
	EXPECT_EQ(renderFrame(next, true), -1);
	EXPECT_EQ(renderFrame(next, false), 1);
}

TEST_F(ThemeRailTest, WheelStepsAndStopsAtTheEnds)
{
	layout.id = "rail-wheel";
	settle();
	const ImVec2 inside(canvasOrigin.x + canvasSize.x / 2, canvasOrigin.y + canvasSize.y / 2);
	renderFrame(inside, false);
	ImGui::GetIO().AddMouseWheelEvent(0, -1);
	settle(inside);
	EXPECT_EQ(centeredRow(), 1);
	ImGui::GetIO().AddMouseWheelEvent(0, 10);
	settle(inside);
	EXPECT_EQ(centeredRow(), 0);
}

TEST_F(ThemeRailTest, DragStepsWithoutLaunching)
{
	layout.id = "rail-drag";
	settle();
	const ImVec2 start = rowCenter(0);
	EXPECT_EQ(renderFrame(start, false), -1);
	EXPECT_EQ(renderFrame(start, true), -1);
	EXPECT_EQ(renderFrame(ImVec2(start.x, start.y - 30), true), -1);
	EXPECT_EQ(renderFrame(ImVec2(start.x, start.y - 60), true), -1);
	EXPECT_EQ(renderFrame(ImVec2(start.x, start.y - 60), false), -1);
	settle();
	EXPECT_EQ(centeredRow(), 1);
}

TEST_F(ThemeRailTest, DoubleClickLaunchesTheRowThatWasClickedBeforeTheRailMoves)
{
	layout.id = "rail-double";
	layout.activation = "doubleClick";
	settle();
	const ImVec2 next = rowCenter(2);
	EXPECT_EQ(renderFrame(next, false), -1);
	EXPECT_EQ(renderFrame(next, true), -1);
	EXPECT_EQ(renderFrame(next, false), -1);
	EXPECT_EQ(renderFrame(next, false), -1);
	// ImGui reports a double-click on the second press.
	EXPECT_EQ(renderFrame(next, true), 2);
	renderFrame(next, false);
}

TEST_F(ThemeRailTest, TheRailStartsMovingAsSoonAsARowIsPressed)
{
	layout.id = "rail-prompt";
	layout.activation = "doubleClick";
	settle();
	const ImVec2 next = rowCenter(1);
	const float before = next.y;
	renderFrame(next, false);
	renderFrame(next, true);
	renderFrame(next, true);
	renderFrame(next, false);
	renderFrame(next, false);
	EXPECT_LT(rowCenter(1).y, before - 1); // Four frames on, well inside the double-click window.
}

TEST_F(ThemeRailTest, ASecondClickLaunchesTheFirstRowEvenWithAnotherRowNowUnderThePointer)
{
	layout.id = "rail-double-moved";
	layout.activation = "doubleClick";
	layout.moveSound = {};
	items = {{"a", "A", {}, {}}, {"b", "B", {}, {}}, {"c", "C", {}, {}}, {"d", "D", {}, {}},
			{"e", "E", {}, {}}, {"f", "F", {}, {}}, {"g", "G", {}, {}}};
	settle();
	const ImVec2 spot = rowCenter(2);
	renderFrame(spot, false);
	renderFrame(spot, true);
	renderFrame(spot, false);
	for (int i = 0; i < 12; ++i) // 0.2 seconds, within the double-click window: the rail has arrived.
		renderFrame(spot, false);
	EXPECT_LT(std::fabs(rowCenter(2).y - (canvasOrigin.y + canvasSize.y / 2)), std::fabs(spot.y - (canvasOrigin.y + canvasSize.y / 2)) / 2);
	EXPECT_EQ(renderFrame(spot, true), 2);
	EXPECT_EQ(renderFrame(spot, false), -1);
	settle();
	EXPECT_EQ(centeredRow(), 2); // The row that slid under the pointer was not selected either.
}

TEST_F(ThemeRailTest, ASlowSecondClickIsAnOrdinaryClickOnTheRowThere)
{
	layout.id = "rail-double-slow";
	layout.activation = "doubleClick";
	items = {{"a", "A", {}, {}}, {"b", "B", {}, {}}, {"c", "C", {}, {}}, {"d", "D", {}, {}},
			{"e", "E", {}, {}}, {"f", "F", {}, {}}, {"g", "G", {}, {}}};
	settle();
	const ImVec2 spot = rowCenter(2);
	renderFrame(spot, false);
	renderFrame(spot, true);
	renderFrame(spot, false);
	settle(spot, 40); // Two thirds of a second.
	EXPECT_EQ(renderFrame(spot, true), -1);
	EXPECT_EQ(renderFrame(spot, false), -1);
	settle();
	EXPECT_EQ(centeredRow(), 4);
}

TEST_F(ThemeRailTest, MoveCallbackFiresForThePlayerButNotAttractOrTheFirstFrame)
{
	layout.id = "rail-move";
	layout.moveSound = "move";
	layout.attract.idleSeconds = 1;
	layout.attract.intervalSeconds = 0.5f;
	int moves = 0;
	const auto render = [&](ImVec2 mouse, bool down) {
		auto& io = ImGui::GetIO();
		io.MousePos = mouse;
		io.MouseDown[0] = down;
		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(0, 0));
		ImGui::SetNextWindowSize(ImVec2(500, 400));
		ImGui::Begin("Theme Library");
		canvasOrigin = ImGui::GetCursorScreenPos();
		canvasSize = ImGui::GetContentRegionAvail();
		bounds.resize(items.size());
		const int result = themes::renderLibrary(layout, {}, items, [&](size_t index) {
			const auto min = ImGui::GetItemRectMin();
			const auto max = ImGui::GetItemRectMax();
			bounds[index] = ImVec4(min.x, min.y, max.x, max.y);
		}, std::nullopt, 1.f, {}, {}, [&](const std::string&) { ++moves; });
		ImGui::End();
		ImGui::EndFrame();
		return result;
	};
	const ImVec2 away(10, 10);
	for (int i = 0; i < 30; ++i)
		render(away, false);
	EXPECT_EQ(moves, 0);
	const ImVec2 next = rowCenter(1);
	render(next, false);
	render(next, true);
	render(next, false);
	EXPECT_EQ(moves, 1);
	render(away, false);
	render(away, false);
	EXPECT_EQ(moves, 1); // The selection held still.
	for (int i = 0; i < 135; ++i) // Two steps: four would wrap back to this row.
		render(away, false);
	EXPECT_NE(centeredRow(), 1); // Attract mode moved on, silently.
	EXPECT_EQ(moves, 1);
}

class ThemeRailKeyboardTest : public ThemeRailTest
{
protected:
	void SetUp() override
	{
		ThemeRailTest::SetUp();
		auto& io = ImGui::GetIO();
		io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
		io.DisplaySize = ImVec2(1400, 800);
		const themes::Theme theme = themes::load(std::string(FLYCAST_TEST_FILES) + "/../../themes/demo-disc");
		layout = theme.layouts[0];
		// The real layout's controls compete for focus; its images need a graphics driver.
		std::vector<themes::Element> kept;
		for (auto element : layout.elements)
			if (element.type != "image" && element.type != "artwork")
			{
				element.buttonImage.clear();
				kept.push_back(element);
			}
		layout.elements = kept;
		layout.attract.idleSeconds = 0;
	}
	void games(int count)
	{
		items.clear();
		for (int i = 0; i < count; ++i)
			items.push_back({"game" + std::to_string(i), "game" + std::to_string(i), {}, {}});
	}
	void frame(ImVec2 mouse = ImVec2(-1, -1), bool down = false)
	{
		auto& io = ImGui::GetIO();
		io.MousePos = mouse;
		io.MouseDown[0] = down;
		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(0, 0));
		ImGui::SetNextWindowSize(ImVec2(1400, 800));
		ImGui::Begin("Theme Library", nullptr, ImGuiWindowFlags_NoDecoration);
		bounds.assign(items.size(), ImVec4(0, 0, 0, 0));
		const int result = themes::renderLibrary(layout, {}, items, [&](size_t index) {
			const auto min = ImGui::GetItemRectMin();
			const auto max = ImGui::GetItemRectMax();
			bounds[index] = ImVec4(min.x, min.y, max.x, max.y);
			browserCenter = ImGui::GetCurrentWindow()->Pos.y + ImGui::GetCurrentWindow()->Size.y / 2;
		}, std::nullopt, 1.f, {}, [&](size_t index) {
			++favouriteHandlerCalls;
			favouriteTarget = static_cast<int>(index);
		});
		if (result >= 0)
			started.push_back(result);
		ImGui::End();
		ImGui::EndFrame();
	}
	std::vector<int> started;
	void press(ImGuiKey key, int held, int after)
	{
		auto& io = ImGui::GetIO();
		io.AddKeyEvent(key, true);
		for (int i = 0; i < 1 + held; ++i)
			frame();
		io.AddKeyEvent(key, false);
		for (int i = 0; i < after; ++i)
			frame();
	}
	int selectedRow() const
	{
		int best = -1;
		float nearest = 1e9f;
		for (size_t i = 0; i < bounds.size(); ++i)
			if (bounds[i].w > bounds[i].y)
			{
				const float distance = std::fabs((bounds[i].y + bounds[i].w) / 2 - browserCenter);
				if (distance < nearest)
				{
					nearest = distance;
					best = static_cast<int>(i);
				}
			}
		return best;
	}
	void settleRail()
	{
		for (int i = 0; i < 60; ++i)
			frame();
	}
	bool focusOnRow() const
	{
		return GImGui->NavWindow != nullptr && std::string(GImGui->NavWindow->Name).find("Browser") != std::string::npos;
	}
	float browserCenter = 0;
	int favouriteHandlerCalls = 0, favouriteTarget = -1;
};

TEST_F(ThemeRailKeyboardTest, DownReachesEveryGameAtAnySpeed)
{
	int run = 0;
	for (int count : {2, 3, 4, 5, 8, 16})
		for (int gap : {1, 2, 3, 4, 6, 10, 20, 40})
			for (int held : {0, 25})
				for (bool clickFirst : {false, true})
				{
					layout.id = "keyboard-" + std::to_string(run++);
					games(count);
					settleRail();
					// Holding Down in the last run may have left the rail.
					ImGui::FocusWindow(ImGui::FindWindowByName("Theme Library"));
					GImGui->NavId = 0;
					settleRail();
					if (clickFirst)
					{
						const ImVec2 row((bounds[0].x + bounds[0].z) / 2, (bounds[0].y + bounds[0].w) / 2);
						frame(row);
						frame(row, true);
						frame(row);
						frame();
						settleRail();
					}
					// Key repeat may step further than one per press, never fewer.
					for (int i = 0; i < count - 1; ++i)
						press(ImGuiKey_DownArrow, held, gap);
					settleRail();
					EXPECT_EQ(selectedRow(), count - 1) << "count " << count << " gap " << gap << " held " << held << " click " << clickFirst;
				}
}

TEST_F(ThemeRailKeyboardTest, TheFirstPressWorksWithNothingFocused)
{
	layout.id = "keyboard-first";
	games(4);
	ImGui::FocusWindow(nullptr);
	settleRail();
	press(ImGuiKey_DownArrow, 0, 40);
	EXPECT_EQ(selectedRow(), 1);
}

TEST_F(ThemeRailKeyboardTest, ArrowsDriveTheRailWhileFocusIsUnseenElsewhere)
{
	layout.id = "keyboard-unseen";
	games(4);
	settleRail();
	press(ImGuiKey_RightArrow, 0, 10); // Focus moves to a button.
	ASSERT_FALSE(focusOnRow());
	GImGui->NavCursorVisible = false; // As after using the mouse.
	press(ImGuiKey_DownArrow, 0, 40);
	EXPECT_EQ(selectedRow(), 1);
	press(ImGuiKey_DownArrow, 0, 40);
	EXPECT_EQ(selectedRow(), 2);
}

TEST_F(ThemeRailKeyboardTest, EachPressStepsExactlyOneGame)
{
	layout.id = "keyboard-steps";
	games(5);
	settleRail();
	for (int expected = 1; expected < 5; ++expected)
	{
		press(ImGuiKey_DownArrow, 0, 40);
		EXPECT_EQ(selectedRow(), expected);
	}
	for (int expected = 3; expected >= 0; --expected)
	{
		press(ImGuiKey_UpArrow, 0, 40);
		EXPECT_EQ(selectedRow(), expected);
	}
}

TEST_F(ThemeRailKeyboardTest, EndsLeaveTheRailAndComingBackKeepsTheSelection)
{
	layout.id = "keyboard-ends";
	games(4);
	settleRail();
	for (int i = 0; i < 3; ++i)
		press(ImGuiKey_DownArrow, 0, 40);
	ASSERT_EQ(selectedRow(), 3);
	EXPECT_TRUE(focusOnRow());
	press(ImGuiKey_DownArrow, 0, 40); // On past the last game, to the buttons below.
	EXPECT_FALSE(focusOnRow());
	EXPECT_EQ(selectedRow(), 3);
	press(ImGuiKey_UpArrow, 0, 40);
	EXPECT_TRUE(focusOnRow());
	EXPECT_EQ(selectedRow(), 3);
	press(ImGuiKey_UpArrow, 0, 40);
	EXPECT_EQ(selectedRow(), 2); // Stepping carries on from the selection.
}

TEST_F(ThemeRailKeyboardTest, RightReachesTheButtonsAndUpReturnsWithoutJumping)
{
	layout.id = "keyboard-return";
	games(8);
	settleRail();
	press(ImGuiKey_DownArrow, 0, 40);
	press(ImGuiKey_DownArrow, 0, 40);
	ASSERT_EQ(selectedRow(), 2);
	press(ImGuiKey_RightArrow, 0, 40);
	EXPECT_FALSE(focusOnRow());
	EXPECT_EQ(selectedRow(), 2);
	press(ImGuiKey_UpArrow, 0, 40); // Lands on whichever row is nearest.
	settleRail();
	EXPECT_TRUE(focusOnRow());
	EXPECT_EQ(selectedRow(), 2);
	press(ImGuiKey_DownArrow, 0, 40);
	EXPECT_EQ(selectedRow(), 3); // Stepping carries on from the selection.
}

TEST_F(ThemeLibraryTest, ButtonTooltipDoesNotInheritTheButtonsTextColor)
{
	layout.id = "tooltip-color";
	layout.browser = {0, 0, 1, 0.5f};
	themes::Element button;
	button.type = "button";
	button.action = "favourite";
	button.rect = {0, 0.6f, 0.5f, 0.2f};
	button.text = "Favourite";
	button.selectedColor = 0xff00ffff; // Magenta: no default style color matches it.
	button.background = 0x000000ff;
	layout.elements.push_back(button);
	items[0].favourite = true;
	items[0].canFavourite = true;
	favouriteHandler = [](size_t) {};
	renderFrame(ImVec2(-1, -1), false);
	renderFrame(ImVec2(-1, -1), false);
	const ImVec4 expected = ImGui::GetStyleColorVec4(ImGuiCol_Text);
	const ImVec2 over(canvasOrigin.x + canvasSize.x * 0.25f, canvasOrigin.y + canvasSize.y * 0.7f);
	const auto& g = *GImGui;
	for (int i = 0; i < 3; ++i)
		renderFrame(over, false);
	EXPECT_EQ(g.ColorStack.Size, 0); // Nothing the tooltip or later widgets could inherit.
	EXPECT_FLOAT_EQ(ImGui::GetStyleColorVec4(ImGuiCol_Text).x, expected.x);
	bool tooltip = false;
	for (ImGuiWindow* window : g.Windows)
		if (std::string(window->Name).find("##Tooltip") != std::string::npos && window->Active)
		{
			tooltip = true;
			ASSERT_GT(window->DrawList->CmdBuffer.Size, 0);
			for (const ImDrawVert& vertex : window->DrawList->VtxBuffer)
				EXPECT_NE(vertex.col, IM_COL32(255, 0, 255, 255)); // The button's text color stayed behind.
		}
	EXPECT_TRUE(tooltip);
}

TEST_F(ThemeRailKeyboardTest, EnterStartsTheSelectedGameAfterSteppingWithTheArrows)
{
	layout.id = "keyboard-enter";
	layout.launchSeconds = 0;
	games(8);
	settleRail();
	press(ImGuiKey_DownArrow, 0, 40);
	press(ImGuiKey_DownArrow, 0, 40);
	ASSERT_EQ(selectedRow(), 2);
	press(ImGuiKey_Enter, 0, 10);
	EXPECT_EQ(started, std::vector<int>{2});
}

TEST_F(ThemeRailKeyboardTest, EnterStartsTheSelectedGameBeforeAnyOtherInput)
{
	layout.id = "keyboard-enter-first";
	layout.launchSeconds = 0;
	games(8);
	settleRail();
	press(ImGuiKey_Enter, 0, 10);
	EXPECT_EQ(started, std::vector<int>{0});
}

TEST_F(ThemeRailKeyboardTest, EnterStartsTheGameOnceWhenTheCursorIsVisibleOnARow)
{
	layout.id = "keyboard-enter-visible";
	layout.launchSeconds = 0;
	games(8);
	settleRail();
	press(ImGuiKey_DownArrow, 0, 40);
	ASSERT_TRUE(focusOnRow());
	ImGui::SetNavCursorVisible(true); // ImGui now confirms the row by itself, and the rail must not as well.
	press(ImGuiKey_Enter, 0, 10);
	EXPECT_EQ(started, std::vector<int>{1});
}

TEST_F(ThemeRailKeyboardTest, EnterPlaysTheLaunchSequenceBeforeTheGameStarts)
{
	layout.id = "keyboard-enter-launch";
	layout.launchSeconds = 0.5f;
	games(8);
	settleRail();
	press(ImGuiKey_DownArrow, 0, 40);
	press(ImGuiKey_Enter, 0, 0);
	EXPECT_TRUE(started.empty());
	for (int i = 0; i < 40; ++i)
		frame();
	EXPECT_EQ(started, std::vector<int>{1});
}

TEST_F(ThemeRailKeyboardTest, FavouriteIsReachableMidRail)
{
	layout.id = "keyboard-favourite";
	games(8);
	for (auto& item : items)
		item.canFavourite = true;
	favouriteHandlerCalls = -1;
	settleRail();
	press(ImGuiKey_DownArrow, 0, 40);
	press(ImGuiKey_DownArrow, 0, 40);
	ASSERT_EQ(selectedRow(), 2);
	favouriteHandlerCalls = 0;
	press(ImGuiKey_RightArrow, 0, 40); // Play.
	press(ImGuiKey_RightArrow, 0, 40); // Favourite.
	press(ImGuiKey_Enter, 0, 10);
	EXPECT_EQ(favouriteHandlerCalls, 1);
	EXPECT_EQ(favouriteTarget, 2);
}

TEST(ThemeDiscRingTest, TheOutlineStaysRoundWhileTheImageTurns)
{
	constexpr int segments = 32;
	const auto still = themes::discRing(100, 200, 50, 0.2f, 0, segments);
	const auto turned = themes::discRing(100, 200, 50, 0.2f, IM_PI / 2, segments);
	ASSERT_EQ(still.size(), static_cast<size_t>((segments + 1) * 2));
	ASSERT_EQ(turned.size(), still.size());
	for (size_t i = 0; i < still.size(); ++i)
	{
		const float reach = i % 2 == 0 ? 50.f : 10.f;
		EXPECT_NEAR(std::hypot(still[i].x - 100, still[i].y - 200), reach, 0.01f);
		// Turning moves the picture, not the shape.
		EXPECT_FLOAT_EQ(turned[i].x, still[i].x);
		EXPECT_FLOAT_EQ(turned[i].y, still[i].y);
		// Corners of the image are cut away: nothing samples outside its inscribed circle.
		EXPECT_NEAR(std::hypot(still[i].u - 0.5f, still[i].v - 0.5f), reach / 100, 0.001f);
	}
	// The first spoke points right. A quarter turn clockwise brings the image's top round to it.
	EXPECT_NEAR(still[0].u, 1, 0.001f);
	EXPECT_NEAR(still[0].v, 0.5f, 0.001f);
	EXPECT_NEAR(turned[0].u, 0.5f, 0.001f);
	EXPECT_NEAR(turned[0].v, 0, 0.001f);
	// The ring closes on itself, leaving no gap at the seam.
	EXPECT_NEAR(still[segments * 2].x, still[0].x, 0.01f);
	EXPECT_NEAR(still[segments * 2].y, still[0].y, 0.01f);
}

TEST(ThemeRailBadgeTest, EachTagShowsTheFirstFieldWithAValue)
{
	themes::Rail rail;
	themes::LibraryItem item;
	EXPECT_TRUE(themes::railBadges(rail, item).empty());
	rail.badges = {{"system"}, {"genre", "region", "format"}};
	EXPECT_TRUE(themes::railBadges(rail, item).empty());
	item.metadata = {{"system", "Dreamcast"}, {"genre", ""}, {"region", "JP"}, {"format", "cdi"}};
	EXPECT_EQ(themes::railBadges(rail, item), (std::vector<std::string>{"Dreamcast", "JP"}));
	item.metadata["genre"] = "Fighting";
	EXPECT_EQ(themes::railBadges(rail, item), (std::vector<std::string>{"Dreamcast", "Fighting"}));
	item.metadata["system"] = "";
	EXPECT_EQ(themes::railBadges(rail, item), (std::vector<std::string>{"Fighting"}));
}

TEST(ThemeMetadataTextTest, JoinsFieldsThatHaveValuesAndFallsBackWhenNoneDo)
{
	themes::Element element;
	element.type = "metadata";
	element.fields = {"publisher", "genre", "region"};
	element.separator = " * ";
	element.text = "Nothing known";
	themes::LibraryItem item;
	EXPECT_EQ(themes::metadataText(element, item), "Nothing known");
	item.metadata = {{"publisher", "Sega"}, {"genre", ""}, {"region", "JP"}};
	EXPECT_EQ(themes::metadataText(element, item), "Sega * JP");
	element.fields.clear();
	element.source = "publisher";
	EXPECT_EQ(themes::metadataText(element, item), "Sega");
}

TEST(ThemeMetadataTextTest, MarqueeTextStaysOnOneLine)
{
	themes::Element element;
	element.type = "metadata";
	element.source = "description";
	themes::LibraryItem item;
	item.metadata = {{"description", "First line\nSecond line"}};
	EXPECT_EQ(themes::metadataText(element, item), "First line\nSecond line");
	element.marqueeSeconds = 10;
	EXPECT_EQ(themes::metadataText(element, item), "First line Second line");
}

TEST_F(ThemeRailTest, FavouriteMarkAddsToARowsDrawing)
{
	const auto rowVertices = [&](bool favourite, const char* id) {
		layout.id = id;
		layout.rail.favouriteMark = true;
		items[0].favourite = favourite;
		renderFrame(ImVec2(-1, -1), false);
		renderFrame(ImVec2(-1, -1), false);
		for (ImGuiWindow* window : GImGui->Windows)
			if (std::string(window->Name).find("themeLibraryBrowser") != std::string::npos)
				return window->DrawList->VtxBuffer.Size;
		return -1;
	};
	const int plain = rowVertices(false, "rail-star-off");
	ASSERT_GT(plain, 0);
	EXPECT_GT(rowVertices(true, "rail-star-on"), plain);
}

class ThemeLaunchTest : public ThemeRailTest
{
protected:
	void SetUp() override
	{
		ThemeRailTest::SetUp();
		layout.launchSeconds = 1;
		layout.launchSound = "launch";
		layout.moveSound = "move";
	}
	int frame(ImVec2 mouse = ImVec2(-1, -1), bool down = false)
	{
		auto& io = ImGui::GetIO();
		io.MousePos = mouse;
		io.MouseDown[0] = down;
		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(0, 0));
		ImGui::SetNextWindowSize(ImVec2(500, 400));
		ImGui::Begin("Theme Library");
		canvasOrigin = ImGui::GetCursorScreenPos();
		canvasSize = ImGui::GetContentRegionAvail();
		bounds.resize(items.size());
		const int result = themes::renderLibrary(layout, {}, items, [&](size_t index) {
			const auto min = ImGui::GetItemRectMin();
			const auto max = ImGui::GetItemRectMax();
			bounds[index] = ImVec4(min.x, min.y, max.x, max.y);
		}, std::nullopt, 1.f, {}, {}, [&](const std::string& sound) { sounds.push_back(sound); });
		launchOverlayActive = false;
		for (ImGuiWindow* window : GImGui->Windows)
			if (std::string(window->Name).find("themeLibraryLaunch") != std::string::npos && window->Active)
				launchOverlayActive = true;
		ImGui::End();
		ImGui::EndFrame();
		return result;
	}
	// Clicks a row in single-click mode, returning what the release reported.
	int clickRow(int index)
	{
		for (int i = 0; i < 30; ++i)
			frame();
		const ImVec2 row = rowCenter(index);
		frame(row);
		frame(row, true);
		return frame(row);
	}
	std::vector<std::string> sounds;
	bool launchOverlayActive = false;
};

TEST_F(ThemeLaunchTest, HoldsTheGameBackForTheSequenceThenReleasesItOnce)
{
	layout.id = "launch-hold";
	EXPECT_EQ(clickRow(1), -1);
	EXPECT_EQ(std::count(sounds.begin(), sounds.end(), "launch"), 1);
	int released = -1, framesWaited = 0;
	for (; framesWaited < 120 && released < 0; ++framesWaited)
		released = frame();
	EXPECT_EQ(released, 1);
	EXPECT_NEAR(framesWaited, 60, 2); // One second at the harness's 60 frames per second.
	for (int i = 0; i < 90; ++i)
		EXPECT_EQ(frame(), -1); // Only once.
	EXPECT_EQ(std::count(sounds.begin(), sounds.end(), "launch"), 1);
}

TEST_F(ThemeLaunchTest, WithoutASequenceTheGameStartsAtOnce)
{
	layout.id = "launch-none";
	layout.launchSeconds = 0;
	EXPECT_EQ(clickRow(1), 1);
	EXPECT_EQ(std::count(sounds.begin(), sounds.end(), "launch"), 0);
}

TEST_F(ThemeLaunchTest, AnyPressSkipsToTheGameThatWasChosen)
{
	layout.id = "launch-skip-key";
	EXPECT_EQ(clickRow(1), -1);
	for (int i = 0; i < 5; ++i)
		EXPECT_EQ(frame(), -1);
	ImGui::GetIO().AddKeyEvent(ImGuiKey_Space, true);
	EXPECT_EQ(frame(), 1);
	ImGui::GetIO().AddKeyEvent(ImGuiKey_Space, false);
	frame();
}

TEST_F(ThemeLaunchTest, ClickingAnotherRowSkipsButStillStartsTheChosenGame)
{
	layout.id = "launch-skip-click";
	EXPECT_EQ(clickRow(1), -1);
	const ImVec2 other = rowCenter(2);
	frame(other);
	int released = frame(other, true);
	if (released < 0)
		released = frame(other);
	EXPECT_EQ(released, 1);
}

TEST_F(ThemeLaunchTest, TheSelectionHoldsStillDuringTheSequence)
{
	layout.id = "launch-still";
	layout.attract.idleSeconds = 0.5f;
	layout.attract.intervalSeconds = 0.5f;
	EXPECT_EQ(clickRow(1), -1);
	sounds.clear();
	const ImVec2 inside(canvasOrigin.x + canvasSize.x / 2, canvasOrigin.y + canvasSize.y / 2);
	frame(inside);
	ImGui::GetIO().AddMouseWheelEvent(0, -1);
	frame(inside);
	for (int i = 0; i < 20; ++i)
		frame(inside);
	EXPECT_EQ(centeredRow(), 1);
	EXPECT_TRUE(sounds.empty());
}

TEST_F(ThemeLaunchTest, ChosenGameLeavingTheListCancelsTheSequence)
{
	layout.id = "launch-gone";
	EXPECT_EQ(clickRow(1), -1);
	items.erase(items.begin() + 1);
	for (int i = 0; i < 90; ++i)
		EXPECT_EQ(frame(), -1);
	EXPECT_FALSE(launchOverlayActive);
}

TEST_F(ThemeLaunchTest, LeavingTheLibraryAbandonsTheSequence)
{
	layout.id = "launch-left";
	EXPECT_EQ(clickRow(1), -1);
	for (int i = 0; i < 90; ++i) // Settings or another screen is showing instead.
	{
		ImGui::NewFrame();
		ImGui::EndFrame();
	}
	for (int i = 0; i < 90; ++i)
		EXPECT_EQ(frame(), -1);
	EXPECT_FALSE(launchOverlayActive);
}

TEST_F(ThemeLaunchTest, OverlayExistsOnlyDuringTheSequence)
{
	layout.id = "launch-overlay";
	frame();
	EXPECT_FALSE(launchOverlayActive);
	EXPECT_EQ(clickRow(1), -1);
	frame();
	EXPECT_TRUE(launchOverlayActive);
}

TEST_F(ThemeRailTest, MoveSoundIsOptional)
{
	layout.id = "rail-no-sound";
	settle();
	const ImVec2 next = rowCenter(1);
	renderFrame(next, false);
	renderFrame(next, true);
	EXPECT_EQ(renderFrame(next, false), 1);
}

TEST_F(ThemeRailTest, BadgesRenderAndDoNotDisturbTheRail)
{
	layout.id = "rail-badges";
	layout.rail.badges = {{"system"}, {"genre"}};
	items[1].metadata = {{"system", "Atomiswave"}, {"genre", "A very long genre description that would otherwise push the title off the row"}};
	settle(ImVec2(-1, -1), 2);
	EXPECT_EQ(centeredRow(), 0);
}

TEST_F(ThemeRailTest, AttractStepsWhenIdleAndStopsOnInput)
{
	layout.id = "rail-attract";
	layout.attract.idleSeconds = 1;
	layout.attract.intervalSeconds = 0.5f;
	settle(ImVec2(10, 10), 50);
	EXPECT_EQ(centeredRow(), 0);
	settle(ImVec2(10, 10), 60);
	const int moved = centeredRow();
	EXPECT_GE(moved, 1);
	// A moving pointer restarts the idle wait, and the selection holds still.
	for (int i = 0; i < 50; ++i)
		renderFrame(ImVec2(10.f + i, 10), false);
	EXPECT_EQ(centeredRow(), moved);
}

TEST_F(ThemeRailTest, AttractWrapsAroundTheLibrary)
{
	layout.id = "rail-wrap";
	layout.attract.idleSeconds = 1;
	layout.attract.intervalSeconds = 0.5f;
	items.resize(2);
	settle(ImVec2(10, 10), 60 + 30 * 2 + 25);
	EXPECT_EQ(centeredRow(), 0);
}

TEST_F(ThemeRailTest, ElementsAppearOnlyInTheirBrowsingState)
{
	layout.id = "rail-when";
	layout.attract.idleSeconds = 1;
	themes::Element panel;
	panel.type = "panel";
	panel.rect = {0, 0, 1, 1};
	panel.when = "attract";
	layout.elements.push_back(panel);
	renderFrame(ImVec2(10, 10), false);
	const int interactive = overlayVertices();
	ASSERT_GE(interactive, 0);
	settle(ImVec2(10, 10), 70);
	EXPECT_GT(overlayVertices(), interactive);
}

TEST_F(ThemeRailTest, BleedElementsReachPastAFixedAspectCanvas)
{
	layout.id = "rail-bleed";
	layout.canvasAspect = 1;
	themes::Element panel;
	panel.type = "panel";
	panel.rect = {0, 0, 1, 1};
	panel.color = 0xff0000ff;
	panel.bleed = true;
	layout.elements.push_back(panel);
	renderFrame(ImVec2(-1, -1), false);
	ImDrawList* drawList = nullptr;
	for (ImGuiWindow* window : GImGui->Windows)
		if (std::string(window->Name).find("themeLibraryOverlay") != std::string::npos)
			drawList = window->DrawList;
	ASSERT_NE(drawList, nullptr);
	ASSERT_GE(drawList->VtxBuffer.Size, 4);
	float width = 0;
	for (const ImDrawVert& vertex : drawList->VtxBuffer)
		width = std::max(width, vertex.pos.x - canvasOrigin.x);
	EXPECT_FLOAT_EQ(width, canvasSize.x);
	EXPECT_GT(canvasSize.x, canvasSize.y); // The panel covers more than the square canvas.
}

TEST_F(ThemeLibraryTest, MarqueeAndSlantedTextDrawWithoutWrapping)
{
	layout.id = "motion-text";
	themes::Element text;
	text.type = "text";
	text.rect = {0, 0, 1, 0.1f};
	text.text = "A long scrolling message";
	text.marqueeSeconds = 10;
	text.slant = 0.2f;
	layout.elements.push_back(text);
	renderFrame(ImVec2(-1, -1), false);
	renderFrame(ImVec2(-1, -1), false);
	EXPECT_NE(bounds[0].w, 0.f);
}

TEST_F(ThemeLibraryTest, SmallGridCellsAndAspectFitAreExplicitLayoutOptions)
{
	layout.id = "small-cells";
	layout.canvasAspect = 2;
	layout.browser = {0, 0, 0.5f, 1};
	layout.columns = 3;
	layout.minItemWidth = 42;
	items.push_back({"third", "Third", {}, {}});
	renderFrame(ImVec2(-1, -1), false);
	EXPECT_NEAR(bounds[0].y, bounds[2].y, 1.f);
	EXPECT_GT(bounds[2].x, bounds[0].x);
	EXPECT_GT(bounds[0].y, canvasOrigin.y);
	layout.minItemWidth = 96;
	renderFrame(ImVec2(-1, -1), false);
	EXPECT_GT(bounds[2].y, bounds[0].y);
	}

TEST_F(ThemeLibraryTest, RackPullOutKeepsTheSelectedGameAndBlocksExtraLaunches)
{
	layout.id = "pull-out-input";
	layout.mode = "rack";
	layout.columns = 3;
	layout.browser = {0, 0, 0.5f, 0.8f};
	layout.elements = {{"metadata", {0.55f, 0.55f, 0.4f, 0.2f}, "title", {}, 0xe15a77ff, 0.035f, -1}};
	items[0].metadata["title"] = "A";
	items[1].metadata["title"] = "BBBB";
	renderFrame(ImVec2(-1, -1), false);
	const ImVec4 other = bounds[1];
	const ImVec2 point((other.x + other.z) * 0.5f, (other.y + other.w) * 0.5f);
	pulledItemId = items[0].id;
	EXPECT_EQ(renderFrame(point, true), -1);
	EXPECT_EQ(renderFrame(point, false), -1);
	EXPECT_EQ(backgroundVertices, 4u);
}

TEST_F(ThemeLibraryTest, RackPullOutMovesFromTheSlotAndTurnsIntoAFrontCover)
{
	themes::RackCaseAnimation animation;
	animation.slot = ImVec4(40, 100, 56, 320);
	animation.viewport = ImVec4(0, 0, 500, 400);
	animation.title = "Game";
	auto extent = [&](float progress) {
		ImGui::NewFrame();
		themes::drawRackCasePullOut(animation, progress);
		const auto& vertices = ImGui::GetForegroundDrawList()->VtxBuffer;
		ImVec4 result(FLT_MAX, FLT_MAX, -FLT_MAX, -FLT_MAX);
		for (const ImDrawVert& vertex : vertices)
		{
			result.x = std::min(result.x, vertex.pos.x);
			result.y = std::min(result.y, vertex.pos.y);
			result.z = std::max(result.z, vertex.pos.x);
			result.w = std::max(result.w, vertex.pos.y);
		}
		ImGui::EndFrame();
		return result;
	};
	const ImVec4 start = extent(0.f), end = extent(1.f);
	EXPECT_NEAR((start.x + start.z) * 0.5f, 48.f, 4.f);
	EXPECT_NEAR(start.w - start.y, 220.f, 6.f);
	EXPECT_GT(end.z - end.x, (start.z - start.x) * 5.f);
	EXPECT_NEAR((end.x + end.z) * 0.5f, 250.f, 20.f);
}

TEST_F(ThemeLibraryTest, KeyboardCanNavigateAndActivateAListItem)
{
	layout.mode = "list";
	layout.fontSize = 0.034f;
	layout.rowHeight = 0.058f;
	layout.textColor = 0xff00ffff;
	layout.selectedTextColor = 0x00ff00ff;
	layout.selectorColor = 0x0000ffff;
	auto& io = ImGui::GetIO();
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
	const ImVec2 away(-1, -1);
	renderFrame(away, false);
	renderFrame(away, false);
	io.AddKeyEvent(ImGuiKey_Tab, true);
	renderFrame(away, false);
	io.AddKeyEvent(ImGuiKey_Tab, false);
	renderFrame(away, false);
	io.AddKeyEvent(ImGuiKey_DownArrow, true);
	renderFrame(away, false);
	io.AddKeyEvent(ImGuiKey_DownArrow, false);
	renderFrame(away, false);
	io.AddKeyEvent(ImGuiKey_Enter, true);
	EXPECT_EQ(renderFrame(away, false), 1);
}

TEST_F(ThemeLibraryTest, CompactListUsesConfiguredRowHeightAndRestoresFontAndStyleAroundCallbacks)
{
	layout.mode = "list";
	layout.browser = {0, 0, 1, 1};
	layout.fontSize = 0.034f;
	layout.rowHeight = 0.058f;
	layout.textColor = 0xddddddff;
	layout.selectedTextColor = 0xffffffff;
	layout.selectorColor = 0x445566ff;
	ImGuiStyle& style = ImGui::GetStyle();
	ImVec2 spacing;
	ImVec4 header, active, hovered;
	ImFont* font = nullptr;
	float fontSize = 0;
	float callbackFontSize = 0;
	int callbacks = 0;
	ImGui::NewFrame();
	ImGui::SetNextWindowPos(ImVec2(0, 0));
	ImGui::SetNextWindowSize(ImVec2(500, 400));
	ImGui::Begin("Compact Theme Library");
	const float canvasHeight = ImGui::GetContentRegionAvail().y;
	spacing = style.ItemSpacing;
	header = style.Colors[ImGuiCol_Header];
	active = style.Colors[ImGuiCol_HeaderActive];
	hovered = style.Colors[ImGuiCol_HeaderHovered];
	font = ImGui::GetFont();
	fontSize = ImGui::GetFontSize();
	bounds.resize(items.size());
	themes::renderLibrary(layout, "compact-layout", items, [&](size_t index) {
		++callbacks;
		const ImVec4 callbackHeader = ImGui::GetStyle().Colors[ImGuiCol_Header];
		EXPECT_FLOAT_EQ(callbackHeader.x, header.x);
		EXPECT_FLOAT_EQ(callbackHeader.y, header.y);
		EXPECT_FLOAT_EQ(ImGui::GetStyle().Colors[ImGuiCol_HeaderActive].x, active.x);
		EXPECT_FLOAT_EQ(ImGui::GetStyle().Colors[ImGuiCol_HeaderHovered].x, hovered.x);
		callbackFontSize = ImGui::GetFontSize();
		const ImVec2 min = ImGui::GetItemRectMin();
		const ImVec2 max = ImGui::GetItemRectMax();
		bounds[index] = ImVec4(min.x, min.y, max.x, max.y);
			const auto& browserVertices = ImGui::GetWindowDrawList()->VtxBuffer;
			browserMesh.assign(browserVertices.begin(), browserVertices.end());
		// Context-menu work can temporarily customize its text without leaking it.
		ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 0, 1, 1));
		ImGui::PushFont(nullptr, ImGui::GetFontSize() + 1.f);
		ImGui::PopFont();
		ImGui::PopStyleColor();
	});
	EXPECT_EQ(ImGui::GetFont(), font);
	EXPECT_FLOAT_EQ(ImGui::GetFontSize(), fontSize);
	EXPECT_FLOAT_EQ(style.ItemSpacing.x, spacing.x);
	EXPECT_FLOAT_EQ(style.ItemSpacing.y, spacing.y);
	EXPECT_FLOAT_EQ(style.Colors[ImGuiCol_Header].x, header.x);
	EXPECT_FLOAT_EQ(style.Colors[ImGuiCol_HeaderActive].x, active.x);
	EXPECT_FLOAT_EQ(style.Colors[ImGuiCol_HeaderHovered].x, hovered.x);
	ImGui::End();
	ImGui::EndFrame();
	ASSERT_EQ(callbacks, 2);
	EXPECT_NEAR(callbackFontSize, layout.fontSize * canvasHeight, 1.0f);
	ASSERT_GT(bounds[0].w - bounds[0].y, 0.f);
	EXPECT_NEAR(bounds[0].w - bounds[0].y,
			std::max(callbackFontSize + 8.f, layout.rowHeight * canvasHeight), 1.0f);
}

// A uniquely colored title lets us check the selected background item without
// a GPU/texture driver. One visible glyph emits four vertices.
TEST_F(ThemeLibraryTest, BackgroundFollowsMouseHoverInTheSameFrameForEveryBrowser)
{
	items[0].title = "A";
	items[1].title = "BBBB";
	for (auto& item : items)
		item.metadata["title"] = item.title;
	for (const char* mode : {"list", "grid", "rack"})
	{
		SCOPED_TRACE(mode);
		layout.id = std::string("hover-background-") + mode;
		layout.mode = mode;
		layout.columns = 2;
		layout.browser = {0, 0, 0.5f, 0.5f};
		layout.elements = {{"metadata", {0.55f, 0.55f, 0.4f, 0.2f}, "title", {}, 0xe15a77ff, 0.035f, -1}};
		renderFrame(ImVec2(-1, -1), false);
		for (size_t index : {1u, 0u})
		{
			const ImVec4 rect = bounds[index];
			const ImVec2 center((rect.x + rect.z) / 2, (rect.y + rect.w) / 2);
			EXPECT_EQ(renderFrame(center, false), -1);
			EXPECT_EQ(backgroundVertices, index == 0 ? 4u : 16u);
		}
	}
}

TEST_F(ThemeLibraryTest, BackgroundFollowsGamepadNavigationAndThenMouseHover)
{
	layout.id = "gamepad-background";
	layout.mode = "list";
	layout.browser = {0, 0, 0.5f, 0.5f};
	layout.elements = {{"metadata", {0.55f, 0.55f, 0.4f, 0.2f}, "title", {}, 0xe15a77ff, 0.035f, -1}};
	items[0].title = "A";
	items[1].title = "BBBB";
	for (auto& item : items)
		item.metadata["title"] = item.title;
	auto& io = ImGui::GetIO();
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
	io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
	const ImVec2 away(-1, -1);
	renderFrame(away, false);
	renderFrame(away, false);
	io.AddKeyEvent(ImGuiKey_Tab, true);
	renderFrame(away, false);
	io.AddKeyEvent(ImGuiKey_Tab, false);
	renderFrame(away, false);
	io.AddKeyEvent(ImGuiKey_GamepadDpadDown, true);
	EXPECT_EQ(renderFrame(away, false), -1);
	io.AddKeyEvent(ImGuiKey_GamepadDpadDown, false);
	EXPECT_EQ(renderFrame(away, false), -1);
	EXPECT_EQ(backgroundVertices, 16u);

	// Mouse movement must take precedence over the previous navigation focus.
	const ImVec4 rect = bounds[0];
	const ImVec2 center((rect.x + rect.z) / 2, (rect.y + rect.w) / 2);
	EXPECT_EQ(renderFrame(center, false), -1);
	EXPECT_EQ(backgroundVertices, 4u);
}

TEST_F(ThemeLibraryTest, RoundedGradientPreservesOpacityInBothDirections)
{
	items.clear();
	themes::Element panel;
	panel.type = "panel";
	panel.rect = {0.1f, 0.1f, 0.8f, 0.8f};
	panel.color = 0xe15a7700;
	panel.endColor = 0xe15a77ff;
	panel.rounding = 12.f;
	panel.zIndex = -1;
	for (const char* direction : {"vertical", "horizontal"})
	{
		SCOPED_TRACE(direction);
		panel.gradient = direction;
		layout.elements = {panel};
		renderFrame(ImVec2(-1, -1), false);
		float transparentEdge = FLT_MAX;
		float opaqueEdge = -FLT_MAX;
		for (const auto& vertex : backgroundMesh)
		{
			if ((vertex.col & ~IM_COL32_A_MASK) != (IM_COL32(0xe1, 0x5a, 0x77, 0) & ~IM_COL32_A_MASK))
				continue;
			const auto alpha = (vertex.col >> IM_COL32_A_SHIFT) & 0xff;
			const float position = panel.gradient == "horizontal" ? vertex.pos.x : vertex.pos.y;
			if (alpha == 0) transparentEdge = std::min(transparentEdge, position);
			if (alpha == 255) opaqueEdge = std::max(opaqueEdge, position);
		}
		EXPECT_LT(transparentEdge, opaqueEdge);
	}
}

TEST_F(ThemeLibraryTest, RoundedThumbnailListRetainsNavigationAndItemBounds)
{
	layout.id = "rounded-thumbnail-list";
	layout.mode = "list";
	layout.showArtwork = true;
	layout.rounding = 8;
	layout.selectorColor = 0x234567aa;
	layout.selectorBorderColor = 0xabcdefee;
	layout.separatorColor = 0x12345677;
	layout.rowHeight = 0.08f;
	items[1].title = "An extremely long title that must not cover the neighbouring row or its controls";
	renderFrame(ImVec2(-1, -1), false);
	const ImVec4 rect = bounds[1];
	EXPECT_LE(bounds[0].w, rect.y);
	const ImVec2 center((rect.x + rect.z) / 2, (rect.y + rect.w) / 2);
	EXPECT_EQ(renderFrame(center, true), -1);
	EXPECT_EQ(renderFrame(center, false), 1);
}

TEST(ThemeLibraryMediaTest, IconMediaSupportsEveryImageCategoryAndRestoresThemeDefault)
{
	const std::array<const char*, 9> sources{
		"", "miximage", "cover", "case", "screenshot", "title", "physical", "fanart", "titlescreen"
	};
	for (size_t i = 0; i < sources.size(); ++i)
	{
		const auto source = themes::iconArtworkSource(static_cast<int>(i));
		ASSERT_TRUE(source.has_value());
		EXPECT_EQ(*source, sources[i]);
	}
	for (int invalid : {-2, -1, 9, 100})
		EXPECT_FALSE(themes::iconArtworkSource(invalid).has_value());
	EXPECT_EQ(themes::iconArtworkSource(10), "banner");
	EXPECT_EQ(themes::iconArtworkSource(11), "backcover");
	EXPECT_EQ(themes::iconArtworkSource(12), "spine");
	EXPECT_EQ(themes::iconArtworkSource(13), "boxtexture");
}

TEST_F(ThemeLibraryTest, RackNavigatesAcrossSpinesAndDownShelvesWithGamepad)
{
	layout.id = "rack-navigation";
	layout.mode = "rack";
	layout.columns = 3;
	layout.itemAspect = 0.13f;
	layout.artworkSource = "spine";
	layout.showTitles = false;
	layout.spacing = 3;
	for (int i = 2; i < 90; ++i)
		items.push_back({std::to_string(i), "A long game title on a missing spine " + std::to_string(i), {}, {}});
	auto& io = ImGui::GetIO();
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
	io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
	const ImVec2 away(-1, -1);
	renderFrame(away, false);
	renderFrame(away, false);
	EXPECT_GT(bounds[0].w - bounds[0].y, bounds[0].z - bounds[0].x);
	EXPECT_LT(bounds[0].z, bounds[1].x);
	for (ImGuiKey key : {ImGuiKey_Tab, ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadDpadDown})
	{
		io.AddKeyEvent(key, true);
		renderFrame(away, false);
		io.AddKeyEvent(key, false);
		renderFrame(away, false);
	}
	io.AddKeyEvent(ImGuiKey_GamepadFaceDown, true);
	EXPECT_EQ(renderFrame(away, false), 4);
}

TEST_F(ThemeLibraryTest, RegionalSpinesReserveFullHeightProportionalSlotsAndWrap)
{
	artworkRoot = std::filesystem::temp_directory_path() / ("hollycast-spines-"
			+ std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	std::filesystem::create_directories(artworkRoot);
	std::array<std::string, 3> paths;
	const std::array<int, 3> widths{39, 87, 680}, heights{680, 680, 87};
	for (size_t i = 0; i < paths.size(); ++i)
	{
		paths[i] = (artworkRoot / (std::to_string(i) + ".png")).string();
		const std::vector<unsigned char> pixels(widths[i] * heights[i] * 3, 255);
		ASSERT_NE(stbi_write_png(paths[i].c_str(), widths[i], heights[i], 3, pixels.data(), widths[i] * 3), 0);
	}
	layout.id = "regional-spines";
	layout.mode = "rack";
	layout.columns = 64;
	layout.itemAspect = 0.045f;
	layout.browser = {0, 0, 1, 1};
	layout.artworkSource = "spine";
	layout.showTitles = false;
	layout.spacing = 3;
	items.assign(30, {"pal", "PAL", {}, {{"artwork.spine", paths[1]}}});
	for (size_t i = 0; i < items.size(); ++i)
		items[i].id = std::to_string(i);
	for (size_t i = 0; i < paths.size(); ++i)
		items[i].metadata["artwork.spine"] = paths[i];
	renderFrame(ImVec2(-1, -1), false);
	for (size_t i = 0; i < paths.size(); ++i)
	{
		SCOPED_TRACE(i);
		EXPECT_NEAR(bounds[i].w - bounds[i].y, bounds[0].w - bounds[0].y, 0.01f);
		// Exclude the one-pixel jewel-case edge on either side of the scan.
		EXPECT_NEAR((bounds[i].z - bounds[i].x - 2.f) / (bounds[i].w - bounds[i].y),
				(i == 0 ? 39.f : 87.f) / 680.f, 0.001f);
	}
	EXPECT_GT(bounds[1].z - bounds[1].x - 2.f, (bounds[0].z - bounds[0].x - 2.f) * 2.f);
	EXPECT_NEAR(bounds[1].z - bounds[1].x, bounds[2].z - bounds[2].x, 0.01f);
	size_t nextShelf = 1;
	while (nextShelf < bounds.size() && bounds[nextShelf].y == bounds[0].y)
	{
		EXPECT_LT(bounds[nextShelf - 1].z, bounds[nextShelf].x);
		++nextShelf;
	}
	ASSERT_LT(nextShelf, bounds.size());
	ASSERT_GT(bounds[nextShelf].y, bounds[0].w);
	const ImVec4 target = bounds[nextShelf];
	const ImVec2 point((target.x + target.z) * 0.5f, target.y + 8.f);
	renderFrame(point, false);
	EXPECT_EQ(renderFrame(point, true), -1);
	EXPECT_EQ(renderFrame(point, false), static_cast<int>(nextShelf));
}

TEST_F(ThemeLibraryTest, PassiveFavouriteStarTracksStateWithoutAddingInteractiveControls)
{
 layout.id = "passive-favourites"; layout.browser = {0, 0, 1, 1}; layout.columns = 2;
 layout.showItemActions = false; layout.showFavouriteMarker = true;
 layout.pixelArt.resolution = 24; layout.pixelArt.dark = 0xe15a77ff;
 items[1].favourite = true;
 renderFrame(ImVec2(-1, -1), false); renderFrame(ImVec2(-1, -1), false);
 const auto ids = itemIds;
 auto markerVertices = [&] {
  return std::count_if(browserMesh.begin(), browserMesh.end(), [](const ImDrawVert& v) { return v.col == IM_COL32(0xe1, 0x5a, 0x77, 0xff); });
 };
 EXPECT_GT(markerVertices(), 0);
 items[1].favourite = false; renderFrame(ImVec2(-1, -1), false);
 EXPECT_EQ(markerVertices(), 0); EXPECT_EQ(ids, itemIds);
 items[1].favourite = true; layout.showFavouriteMarker = false; renderFrame(ImVec2(-1, -1), false);
 EXPECT_EQ(markerVertices(), 0); EXPECT_EQ(ids, itemIds);
}

TEST(ThemeStatsTest, CountsActualGamesAndUsesRawHistory)
{
	std::vector<themes::LibraryItem> games(4);
	games[0].isGame = false;
	games[0].favourite = true; games[0].playTimeSeconds = 360000;
	games[1].favourite = true; games[1].playTimeSeconds = 7200; games[1].lastPlayed = 1000;
	games[2].playTimeSeconds = 1800; // Duration without a recorded timestamp is still played.
	EXPECT_EQ(themes::libraryStat("gameCount", games, 1, 16, 2000), 3);
	EXPECT_EQ(themes::libraryStat("favouriteCount", games, 1, 16, 2000), 1);
	EXPECT_EQ(themes::libraryStat("unplayedCount", games, 1, 16, 2000), 1);
	EXPECT_EQ(themes::libraryStat("totalPlayHours", games, 1, 16, 2000), 2.5);
	EXPECT_EQ(themes::libraryStat("maxPlayHours", games, 1, 16, 2000), 2);
	EXPECT_EQ(themes::libraryStat("playHours", games, 2, 16, 2000), .5);
	EXPECT_FALSE(themes::libraryStat("playHours", games, 0, 16, 2000));
	EXPECT_FALSE(themes::libraryStat("neglect", games, 2, 16, 2000));
	EXPECT_FALSE(themes::libraryStat("unrecognized", games, 0, 16, 2000));
}

TEST(ThemeStatsTest, RecencyAndPageStatisticsHandleEmptyFutureAndOldHistory)
{
	std::vector<themes::LibraryItem> games(33);
	const int64_t now = 100000000;
	EXPECT_EQ(themes::libraryStat("neglect", games, 0, 16, now), 1);
	games[0].lastPlayed = now + 60;
	EXPECT_EQ(themes::libraryStat("neglect", games, 0, 16, now), .05);
	games[0].lastPlayed = now - 86400 * 800;
	EXPECT_EQ(themes::libraryStat("neglect", games, 0, 16, now), 1);
	EXPECT_EQ(themes::libraryStat("page", games, 32, 16, now), 3);
	EXPECT_EQ(themes::libraryStat("pageCount", games, 32, 16, now), 3);
	EXPECT_EQ(themes::libraryStat("position", games, 32, 16, now), 33);
	EXPECT_EQ(themes::libraryStat("pageCount", {}, -1, 16, now), 0);
	EXPECT_EQ(themes::libraryStat("page", {}, -1, 16, now), 0);
	EXPECT_FALSE(themes::libraryStat("neglect", {}, -1, 16, now));
}

TEST_F(ThemeLibraryTest, StatisticsAndMetersFollowHistoryAndFilteringOnEveryDraw)
{
	layout.id = "live-library-statistics";
	layout.browser = {0, 0, 1, 1};
	const std::array<const char*, 5> sources{{"gameCount", "favouriteCount", "unplayedCount", "totalPlayHours", "maxPlayHours"}};
	for (size_t i = 0; i < sources.size(); ++i)
	{
		themes::Element stat;
		stat.type = "stat"; stat.source = sources[i]; stat.rect = {.05f, .05f + .12f * i, .3f, .1f};
		stat.color = 0xe15a77ff; stat.digits = 3; stat.valueScale = 2; stat.zIndex = i % 2 ? -1 : 0;
		layout.elements.push_back(stat);
		auto meter = stat;
		meter.type = "meter"; meter.rect.x = .5f; meter.maximum = 20;
		layout.elements.push_back(meter);
	}
	const auto authored = layout.elements;
	items.resize(4);
	items[0].isGame = false; items[0].favourite = true; items[0].playTimeSeconds = 360000;
	items[1].favourite = true; items[1].playTimeSeconds = 7200; items[1].lastPlayed = 1000;
	items[2].playTimeSeconds = 1800;
	auto mesh = [&] {
		std::vector<ImDrawVert> result;
		for (const auto* vertices : {&backgroundMesh, &overlayMesh})
			for (const auto& vertex : *vertices)
				if (vertex.col == IM_COL32(0xe1, 0x5a, 0x77, 0xff)) result.push_back(vertex);
		return result;
	};
	auto expectValues = [&](const std::array<double, 5>& values) {
		layout.elements = authored;
		renderFrame(ImVec2(-1, -1), false);
		const auto actual = mesh();
		for (size_t i = 0; i < values.size(); ++i)
		{
			auto& text = layout.elements[i * 2];
			text.type = "text";
			text.text = std::to_string(static_cast<int>(values[i] * 2));
			text.text.insert(0, 3 - text.text.size(), '0');
			auto& meter = layout.elements[i * 2 + 1];
			meter.source = "pageCount";
			meter.valueScale = values[i] * 2;
		}
		renderFrame(ImVec2(-1, -1), false);
		const auto expected = mesh();
		ASSERT_EQ(actual.size(), expected.size());
		for (size_t i = 0; i < actual.size(); ++i)
		{
			EXPECT_NEAR(actual[i].pos.x, expected[i].pos.x, .001f);
			EXPECT_NEAR(actual[i].pos.y, expected[i].pos.y, .001f);
			EXPECT_FLOAT_EQ(actual[i].uv.x, expected[i].uv.x);
			EXPECT_FLOAT_EQ(actual[i].uv.y, expected[i].uv.y);
		}
	};
	renderFrame(ImVec2(-1, -1), false);
	expectValues({3, 1, 1, 2.5, 2});
	items[1].favourite = false; items[3].playTimeSeconds = 3600;
	expectValues({3, 0, 0, 3.5, 2});
	items.erase(items.begin() + 1);
	expectValues({2, 0, 0, 1.5, 1});
	items.clear();
	expectValues({0, 0, 0, 0, 0});
}

TEST_F(ThemeLibraryTest, PagedGridSubmitsOneWaveAndPageButtonsReachThePartialLastWave)
{
	layout.id = "paged-grid-buttons";
	layout.browser = {0,0,.6f,1}; layout.columns = 2; layout.minItemWidth = 32;
	layout.pagedGrid.rows = 2; layout.activation = "doubleClick";
	items.clear();
	for (int i=0; i<9; ++i) items.push_back({std::to_string(i), "Game " + std::to_string(i), {}, {}});
	layout.elements = {{"button", {.65f,.3f,.3f,.15f}, {}, "Next"}};
	layout.elements[0].action = "nextPage";
	const ImVec2 away(-1,-1);
	renderFrame(away,false);
	EXPECT_NE(itemIds[0],0u); EXPECT_NE(itemIds[3],0u); EXPECT_EQ(itemIds[4],0u);
	const ImVec2 next(canvasOrigin.x+canvasSize.x*.8f,canvasOrigin.y+canvasSize.y*.375f);
	for (int page=0; page<2; ++page)
	{
		renderFrame(next,false); renderFrame(next,true); EXPECT_EQ(renderFrame(next,false),-1);
		renderFrame(away,false);
	}
	EXPECT_EQ(itemIds[0],0u); EXPECT_EQ(itemIds[7],0u); EXPECT_NE(itemIds[8],0u);
	layout.elements[0].action = "previousPage";
	renderFrame(next,false); renderFrame(next,true); renderFrame(next,false); renderFrame(away,false);
	EXPECT_NE(itemIds[4],0u); EXPECT_NE(itemIds[7],0u); EXPECT_EQ(itemIds[8],0u);
}

TEST_F(ThemeLibraryTest, PagedGridKeyboardMovesAcrossWaveBoundaryAndConfirmsActualGame)
{
	layout.id = "paged-grid-keys";
	layout.browser = {0,0,1,1}; layout.columns = 2; layout.pagedGrid.rows = 2;
	layout.activation = "doubleClick";
	items.clear();
	for (int i=0; i<8; ++i) items.push_back({std::to_string(i), "Game", {}, {}});
	ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
	const ImVec2 away(-1,-1);
	renderFrame(away,false); renderFrame(away,false);
	for (int i=0; i<2; ++i)
	{
		ImGui::GetIO().AddKeyEvent(ImGuiKey_DownArrow,true); renderFrame(away,false);
		ImGui::GetIO().AddKeyEvent(ImGuiKey_DownArrow,false); renderFrame(away,false);
	}
	EXPECT_NE(itemIds[4],0u);
	ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter,true);
	EXPECT_EQ(renderFrame(away,false),4);
}

TEST_F(ThemeLibraryTest, SelectionAnchorsFollowTheChosenCellAndTimedUnplayedBannerExpires)
{
	layout.id = "selection-effect-geometry";
	layout.browser = {0,0,1,.7f}; layout.columns = 2; layout.pagedGrid.rows = 1;
	layout.activation = "doubleClick"; items[0].playTimeSeconds = 1;
	themes::Element follower{"panel", {.4f,.8f,.03f,.05f}, {}, {}, 0x07ea92ff};
	follower.anchor = "selectionX";
	themes::Element banner{"panel", {.1f,.5f,.8f,.1f}, {}, {}, 0xea0792ff};
	banner.when = "unplayed"; banner.onSelection = .25f;
	layout.elements = {follower,banner};
	const auto colored = [&](ImU32 col) {
		std::vector<ImVec2> points;
		for (const auto& vertex: overlayMesh) if (vertex.col == col) points.push_back(vertex.pos);
		return points;
	};
	const ImU32 green=IM_COL32(7,234,146,255), pink=IM_COL32(234,7,146,255);
	renderFrame(ImVec2(-1,-1),false);
	const auto first = colored(green);
	ASSERT_FALSE(first.empty()); EXPECT_TRUE(colored(pink).empty());
	const ImVec4 box = bounds[1]; const ImVec2 second((box.x+box.z)/2,(box.y+box.w)/2);
	renderFrame(second,false); renderFrame(second,true); renderFrame(second,false);
	const auto moved = colored(green);
	ASSERT_FALSE(moved.empty()); EXPECT_GT(moved.front().x,first.front().x);
	EXPECT_FALSE(colored(pink).empty());
	ImGui::GetIO().DeltaTime = .4f; renderFrame(ImVec2(-1,-1),false);
	EXPECT_TRUE(colored(pink).empty()); EXPECT_FALSE(colored(green).empty());
	items[1].isGame = false;
	layout.id = "selection-device-not-a-boss";
	renderFrame(second,true); renderFrame(second,false);
	EXPECT_TRUE(colored(pink).empty());
}

TEST_F(ThemeLibraryTest, PagedGridFitsItsRowsAtLargeIconScaleAndTabCanLeaveIt)
{
	layout.id = "paged-grid-large-scale"; layout.browser={0,0,.6f,1};
	layout.columns=2; layout.minItemWidth=32; layout.pagedGrid.rows=4;
	layout.spacing=48; iconScale=2;
	items.resize(4);
	for (int i=0;i<4;++i) items[i].id=std::to_string(i);
	layout.elements={{"button",{.65f,.3f,.3f,.15f},{},"Next"}};
	layout.elements[0].action="next";
	ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
	const ImVec2 away(-1,-1);
	renderFrame(away,false); renderFrame(away,false);
	for (size_t i=0;i<items.size();++i)
	{
		ASSERT_NE(itemIds[i],0u);
		EXPECT_GE(bounds[i].y,browserViewport.y-1);
		EXPECT_LE(bounds[i].w,browserViewport.w+1);
	}
	ImGui::GetIO().AddKeyEvent(ImGuiKey_Tab,true); renderFrame(away,false);
	ImGui::GetIO().AddKeyEvent(ImGuiKey_Tab,false); renderFrame(away,false);
	const ImGuiID before=GImGui->NavId;
	ImGui::GetIO().AddKeyEvent(ImGuiKey_Tab,true); renderFrame(away,false);
	ImGui::GetIO().AddKeyEvent(ImGuiKey_Tab,false); renderFrame(away,false);
	EXPECT_NE(GImGui->NavId,before);
}

TEST_F(ThemeLibraryTest, FingerSwipesScrollEveryContinuousBrowserWithoutActivatingOrCrossingPanes)
{
	ImGui::GetIO().MouseSource = ImGuiMouseSource_TouchScreen;
	items.clear();
	for (int i = 0; i < 100; ++i)
		items.push_back({std::to_string(i), "Game " + std::to_string(i), {}, {}});
	for (const char* mode : {"list", "grid", "rack"})
	{
		SCOPED_TRACE(mode);
		layout = {};
		layout.id = std::string("finger-scroll-") + mode;
		layout.mode = mode;
		layout.browser = {0, 0, 0.6f, 1};
		layout.rowHeight = 0.16f;
		layout.columns = 2;
		const ImVec2 away(-1, -1);
		renderFrame(away, false);
		renderFrame(away, false);
		ASSERT_NE(browserWindow, nullptr);
		ASSERT_GT(browserWindow->ScrollMax.y, 0.f);
		const ImVec2 start(browserWindow->InnerRect.GetCenter().x, browserWindow->InnerRect.Max.y - 30.f);
		renderFrame(start, false);
		EXPECT_EQ(renderFrame(start, true), -1);
		for (int distance : {30, 60, 90})
			EXPECT_EQ(renderFrame(start - ImVec2(0, static_cast<float>(distance)), true), -1);
		EXPECT_EQ(renderFrame(start - ImVec2(0, 90), false), -1);
		renderFrame(away, false);
		EXPECT_GT(browserWindow->Scroll.y, 40.f);
		// A new finger stops momentum, and a drag that started in the other
		// column cannot take over this browser simply by crossing its boundary.
		renderFrame(start, true);
		renderFrame(start, true);
		const float stopped = browserWindow->Scroll.y;
		renderFrame(start, true);
		EXPECT_FLOAT_EQ(browserWindow->Scroll.y, stopped);
		renderFrame(start, false);
		const ImVec2 outside(canvasOrigin.x + canvasSize.x * 0.9f, start.y);
		renderFrame(outside, false);
		renderFrame(outside, true);
		renderFrame(start - ImVec2(0, 100), true);
		renderFrame(start - ImVec2(0, 100), false);
		renderFrame(away, false);
		EXPECT_FLOAT_EQ(browserWindow->Scroll.y, stopped);
	}
}

TEST_F(ThemeLibraryTest, FingerSwipesLeaveSelectedGameDetailsInPlace)
{
	ImGui::GetIO().MouseSource = ImGuiMouseSource_TouchScreen;
	for (bool authored : {false, true})
	{
		SCOPED_TRACE(authored);
		layout = {};
		layout.id = authored ? "finger-authored-details" : "finger-scaled-details";
		layout.browser = {0, 0, 0.45f, 1};
		iconScale = 2.f;
		themes::Element element;
		element.type = authored ? "details" : "metadata";
		element.rect = {0.5f, 0, 0.5f, 0.8f};
		element.source = "description";
		element.fields = authored ? std::vector<std::string>{"description"} : std::vector<std::string>{};
		layout.elements = {element};
		items[0].metadata["description"] = std::string(10000, 'A');
		renderFrame(ImVec2(-1, -1), false);
		renderFrame(ImVec2(-1, -1), false);
		ImGuiWindow* pane = nullptr;
		if (authored)
			for (ImGuiWindow* window : GImGui->Windows)
				if (window->Active && std::string(window->Name).find("##details_") != std::string::npos)
					pane = window;
		if (authored) { ASSERT_NE(pane, nullptr); }
		const ImVec2 start = canvasOrigin + ImVec2(canvasSize.x * 0.75f, canvasSize.y * 0.7f);
		const auto fixedText = overlayMesh;
		renderFrame(start, false);
		renderFrame(start, true);
		renderFrame(start - ImVec2(0, 40), true);
		renderFrame(start - ImVec2(0, 80), true);
		renderFrame(start - ImVec2(0, 80), false);
		renderFrame(ImVec2(-1, -1), false);
		if (pane) { EXPECT_FLOAT_EQ(pane->ScrollMax.y, 0.f); }
		ASSERT_EQ(overlayMesh.size(), fixedText.size());
		for (size_t i = 0; i < fixedText.size(); ++i)
			EXPECT_FLOAT_EQ(overlayMesh[i].pos.y, fixedText[i].pos.y);
		EXPECT_FLOAT_EQ(browserWindow->Scroll.y, 0.f);
	}
}

TEST_F(ThemeLibraryTest, FingerSwipesTurnTheOrbitAndPagedGridWithoutLaunching)
{
	ImGui::GetIO().MouseSource = ImGuiMouseSource_TouchScreen;
	for (bool orbit : {false, true})
	{
		SCOPED_TRACE(orbit);
		layout = {};
		layout.id = orbit ? "finger-orbit" : "finger-page";
		layout.mode = orbit ? "orbit" : "grid";
		layout.browser = {0, 0, 1, 0.8f};
		layout.columns = 2;
		layout.pagedGrid.rows = orbit ? 0 : 2;
		layout.elements = {{"button", {0.3f, 0.85f, 0.4f, 0.1f}, {}, "Play"}};
		layout.elements[0].action = "activate";
		items.clear();
		for (int i = 0; i < 12; ++i) items.push_back({std::to_string(i), "Game", {}, {}});
		renderFrame(ImVec2(-1, -1), false);
		renderFrame(ImVec2(-1, -1), false);
		const ImVec2 start = browserWindow->InnerRect.GetCenter();
		const ImVec2 delta = orbit ? ImVec2(150, 0) : ImVec2(0, 120);
		renderFrame(start, false);
		EXPECT_EQ(renderFrame(start, true), -1);
		EXPECT_EQ(renderFrame(start - delta * 0.5f, true), -1);
		EXPECT_EQ(renderFrame(start - delta, true), -1);
		EXPECT_EQ(renderFrame(start - delta, false), -1);
		renderFrame(ImVec2(-1, -1), false);
		const ImVec2 play(canvasOrigin.x + canvasSize.x * 0.5f, canvasOrigin.y + canvasSize.y * 0.9f);
		renderFrame(play, false);
		renderFrame(play, true);
		EXPECT_GT(renderFrame(play, false), 0);
	}
}

TEST_F(ThemeLibraryTest, CarouselCentersTheSelectionAndMovesWithWheelAndTouchFlick)
{
	ImGui::GetIO().MouseSource = ImGuiMouseSource_TouchScreen;
	layout.id = "carousel-input";
	layout.mode = "carousel";
	layout.browser = {0.04f, 0.2f, 0.92f, 0.42f};
	layout.columns = 5;
	layout.itemAspect = 0.78f;
	layout.spacing = 12.f;
	layout.inactiveOpacity = 0.94f;
	items.clear();
	for (int i = 0; i < 8; ++i)
		items.push_back({std::to_string(i), "Game", {}, {}});
	const ImVec2 away(-1, -1);
	const auto frame = [&](ImVec2 pointer, bool down) {
		bounds.assign(items.size(), ImVec4(0, 0, 0, 0));
		return renderFrame(pointer, down);
	};
	const auto settle = [&](ImVec2 pointer) {
		for (int i = 0; i < 48; ++i)
			frame(pointer, false);
	};
	const auto centerX = [&](size_t index) { return (bounds[index].x + bounds[index].z) * 0.5f; };
	settle(away);
	const ImVec2 center = browserWindow->InnerRect.GetCenter();
	EXPECT_NEAR(centerX(0), center.x, 1.f);

	ImGui::GetIO().AddMouseWheelEvent(0, -1);
	settle(center);
	EXPECT_NEAR(centerX(1), center.x, 1.f);

	EXPECT_EQ(frame(center, true), -1);
	EXPECT_EQ(frame(center - ImVec2(120.f, 0.f), true), -1);
	EXPECT_EQ(frame(center - ImVec2(120.f, 0.f), false), -1);
	settle(away);
	EXPECT_NEAR(centerX(6), center.x, 1.f);
	const auto expectInViewport = [&](size_t index) {
		EXPECT_NE(itemIds[index], 0u);
		EXPECT_GE(bounds[index].x, browserViewport.x - 1.f);
		EXPECT_LE(bounds[index].z, browserViewport.z + 1.f);
	};
	for (const size_t index : {0u, 4u, 5u, 6u, 7u})
		expectInViewport(index);

	layout.columns = 4;
	settle(away);
	EXPECT_NEAR(centerX(6), center.x, 1.f);
	EXPECT_EQ(itemIds[0], 0u);
	for (const size_t index : {4u, 5u, 6u, 7u})
	{
		expectInViewport(index);
	}
}

TEST_F(ThemeLibraryTest, CarouselKeyboardNavigationWrapsAndConfirmActivatesSelection)
{
	layout.id = "carousel-keyboard-wrap";
	layout.mode = "carousel";
	layout.browser = {0, 0, 1, 0.8f};
	items.clear();
	for (int i = 0; i < 6; ++i)
		items.push_back({std::to_string(i), "Game", {}, {}});
	ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
	const ImVec2 away(-1, -1);
	for (int i = 0; i < 2; ++i) renderFrame(away, false);
	ImGui::GetIO().AddKeyEvent(ImGuiKey_LeftArrow, true);
	renderFrame(away, false);
	ImGui::GetIO().AddKeyEvent(ImGuiKey_LeftArrow, false);
	for (int i = 0; i < 48; ++i) renderFrame(away, false);
	const ImVec2 center = browserWindow->InnerRect.GetCenter();
	EXPECT_NEAR((bounds[5].x + bounds[5].z) * 0.5f, center.x, 1.f);
	ImGui::GetIO().AddKeyEvent(ImGuiKey_Enter, true);
	EXPECT_EQ(renderFrame(away, false), 5);
}

TEST_F(ThemeLibraryTest, CarouselHandlesEmptyAndSingleItemLibraries)
{
	layout.id = "carousel-empty-and-single";
	layout.mode = "carousel";
	layout.browser = {0, 0, 1, 0.8f};
	items.clear();
	EXPECT_EQ(renderFrame(ImVec2(-1, -1), false), -1);
	EXPECT_EQ(browserWindow, nullptr);
	items.push_back({"only", "Only Game", {}, {}});
	renderFrame(ImVec2(-1, -1), false);
	const ImVec2 center = browserWindow->InnerRect.GetCenter();
	EXPECT_NEAR((bounds[0].x + bounds[0].z) * 0.5f, center.x, 1.f);
}

TEST_F(ThemeLibraryTest, EveryBundledLayoutPreviewsOnTouchAndHasAnExplicitPlayButton)
{
	ImGui::GetIO().MouseSource = ImGuiMouseSource_TouchScreen;
	windowSize = ImVec2(1400, 800);
	ImGui::GetIO().DisplaySize = windowSize;
	const auto root = std::filesystem::path(FLYCAST_TEST_FILES) / "../../themes";
	for (const auto& directory : std::filesystem::directory_iterator(root))
	{
		if (!directory.is_directory()) continue;
		const themes::Theme theme = themes::load(directory.path().string());
		ASSERT_FALSE(theme.layouts.empty());
		for (const auto& authored : theme.layouts)
		{
			SCOPED_TRACE(theme.id + "/" + authored.id);
			layout = authored;
			layout.id = theme.id + "-touch-" + authored.id;
			layout.launchSeconds = 0;
			layout.attract.idleSeconds = 0;
			std::optional<themes::Rect> playRect;
			for (auto& element : layout.elements)
			{
				element.buttonImage.clear();
				if (element.type == "button" && element.action == "activate") playRect = element.rect;
			}
			ASSERT_TRUE(playRect.has_value());
			const ImRect browser(layout.browser.x, layout.browser.y,
					layout.browser.x + layout.browser.w, layout.browser.y + layout.browser.h);
			const ImRect playButton(playRect->x, playRect->y, playRect->x + playRect->w, playRect->y + playRect->h);
			EXPECT_FALSE(browser.Overlaps(playButton));
			layout.elements.erase(std::remove_if(layout.elements.begin(), layout.elements.end(), [](const themes::Element& e) {
				return e.type == "artwork" || e.type == "image";
			}), layout.elements.end());
			renderFrame(ImVec2(-1, -1), false);
			renderFrame(ImVec2(-1, -1), false);
			const int target = layout.mode == "orbit" ? 0 : 1;
			const ImVec4 box = bounds[target];
			const ImVec2 point((box.x + box.z) * 0.5f, (box.y + box.w) * 0.5f);
			renderFrame(point, false);
			// Repeated taps still inspect; only the separate Play control launches.
			for (int tap = 0; tap < 2; ++tap)
			{
				const ImVec4 current = bounds[target];
				const ImVec2 tapPoint((current.x + current.z) * 0.5f, (current.y + current.w) * 0.5f);
				EXPECT_EQ(renderFrame(tapPoint, true), -1);
				EXPECT_EQ(renderFrame(tapPoint, false), -1);
			}
			ImVec2 size = canvasSize, origin = canvasOrigin;
			if (layout.canvasAspect > 0)
			{
				size.x = std::min(size.x, size.y * layout.canvasAspect);
				size.y = size.x / layout.canvasAspect;
				origin = origin + (canvasSize - size) * 0.5f;
			}
			const ImVec2 play = origin + ImVec2((playRect->x + playRect->w * 0.5f) * size.x,
					(playRect->y + playRect->h * 0.5f) * size.y);
			renderFrame(play, false);
			renderFrame(play, true);
			EXPECT_EQ(renderFrame(play, false), target);
			renderFrame(ImVec2(-1, -1), false);
		}
	}
}

TEST_F(ThemeLibraryTest, MissingArtworkControlsLookDisabledUntilTheirMediaIsAvailable)
{
	layout.id = "missing-artwork-feedback";
	layout.browser = {0, 0, 0.5f, 1};
	themes::Element button;
	button.type = "button";
	button.action = "artwork";
	button.source = "miximage";
	button.text = "Mix";
	button.rect = {0.6f, 0.7f, 0.3f, 0.15f};
	button.fontSize = 0.04f;
	button.color = 0x7f43c2ff;
	layout.elements = {button};
	auto textAlpha = [] {
		int maximum = 0;
		for (const auto* window : GImGui->Windows)
			if (window->Active)
				for (const auto& vertex : window->DrawList->VtxBuffer)
					if ((vertex.col & 0xffffff) == (IM_COL32(0x7f, 0x43, 0xc2, 0xff) & 0xffffff))
						maximum = std::max(maximum, static_cast<int>(vertex.col >> IM_COL32_A_SHIFT));
		return maximum;
	};
	renderFrame(ImVec2(-1, -1), false);
	renderFrame(ImVec2(-1, -1), false);
	EXPECT_GT(textAlpha(), 0);
	EXPECT_LT(textAlpha(), 255);
	items[0].metadata["artwork.miximage"] = "/available-mix.png";
	renderFrame(ImVec2(-1, -1), false);
	EXPECT_EQ(textAlpha(), 255);
}

TEST_F(ThemeLibraryTest, EveryBundledLayoutClearsGameDetailsAndDisablesActionsWhenResultsBecomeEmpty)
{
	const auto root = std::filesystem::path(FLYCAST_TEST_FILES) / "../../themes";
	const ImVec2 away(-1, -1);
	int favouriteCalls = 0;
	favouriteHandler = [&](size_t) { ++favouriteCalls; };
	for (const auto& directory : std::filesystem::directory_iterator(root))
	{
		if (!directory.is_directory()) continue;
		const auto theme = themes::load(directory.path().string());
		for (const auto& authored : theme.layouts)
		for (const auto size : {ImVec2(1400, 800), ImVec2(600, 900)})
		{
			SCOPED_TRACE(theme.id + "/" + authored.id);
			SCOPED_TRACE(size.x);
			layout = authored;
			layout.id += "-empty-transition-" + std::to_string(static_cast<int>(size.x));
			layout.attract.idleSeconds = 0;
			layout.launchSeconds = 0;
			windowSize = ImGui::GetIO().DisplaySize = size;
			// Identify game metadata in the submitted geometry without depending on
			// a GPU, cached artwork, or the colour choices made by a theme author.
			items = {{"game", "A game with metadata", {}, {{"title", "A game with metadata"}}}};
			for (auto& element : layout.elements)
			{
				element.buttonImage.clear();
				if (element.type == "metadata" || element.type == "details")
				{
					element.color = 0xe15a77ff;
					items[0].metadata[element.source] = "Metadata value";
					for (const auto& field : element.fields) items[0].metadata[field] = "Metadata value";
				}
			}
			layout.elements.erase(std::remove_if(layout.elements.begin(), layout.elements.end(), [](const auto& element) {
				return element.type == "image" || element.type == "artwork";
			}), layout.elements.end());
			auto metadataVertices = [] {
				size_t count = 0;
				for (const auto* window : GImGui->Windows)
					if (window->Active)
						for (const auto& vertex : window->DrawList->VtxBuffer)
							if (vertex.col == IM_COL32(0xe1, 0x5a, 0x77, 0xff)) ++count;
				return count;
			};
			renderFrame(away, false);
			renderFrame(away, false);
			EXPECT_GT(metadataVertices(), 0u);
			items.clear();
			EXPECT_EQ(renderFrame(away, false), -1);
			EXPECT_EQ(metadataVertices(), 0u);
			ImVec2 canvas = canvasSize, origin = canvasOrigin;
			if (layout.canvasAspect > 0)
			{
				canvas.x = std::min(canvas.x, canvas.y * layout.canvasAspect);
				canvas.y = canvas.x / layout.canvasAspect;
				origin = origin + (canvasSize - canvas) * 0.5f;
			}
			for (const auto& element : layout.elements)
				if (element.type == "button")
				{
					const ImVec2 center = origin + ImVec2((element.rect.x + element.rect.w * 0.5f) * canvas.x,
							(element.rect.y + element.rect.h * 0.5f) * canvas.y);
					renderFrame(center, false);
					EXPECT_EQ(renderFrame(center, true), -1);
					EXPECT_EQ(renderFrame(center, false), -1);
				}
			EXPECT_EQ(favouriteCalls, 0);
			items = {{"replacement", "Replacement game", {}, {{"title", "Replacement game"}}}};
			EXPECT_EQ(renderFrame(away, false), -1);
			EXPECT_GT(metadataVertices(), 0u);
		}
	}
}

TEST_F(ThemeLibraryTest, GamepadBrowsesAndConfirmsEveryBrowserAfterTouchInput)
{
	auto& io = ImGui::GetIO();
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
	io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
	io.MouseSource = ImGuiMouseSource_TouchScreen;
	for (bool analog : {false, true})
	for (const char* mode : {"list", "grid", "rack", "rail", "orbit", "paged"})
	{
		SCOPED_TRACE(mode);
		SCOPED_TRACE(analog);
		layout = {};
		layout.id = std::string("controller-after-touch-") + mode + (analog ? "-stick" : "-dpad");
		layout.mode = std::string(mode) == "paged" ? "grid" : mode;
		layout.pagedGrid.rows = std::string(mode) == "paged" ? 2 : 0;
		layout.browser = {0, 0, 1, 1};
		layout.columns = 2;
		layout.activation = "doubleClick";
		items.clear();
		for (int i = 0; i < 8; ++i) items.push_back({std::to_string(i), "Game", {}, {}});
		const ImVec2 away(-1, -1);
		renderFrame(away, false);
		renderFrame(away, false);
		ASSERT_NE(itemIds[0], 0u);
		ImGui::SetFocusID(itemIds[0], browserWindow);
		renderFrame(away, false);
		const bool vertical = layout.mode == "list" || layout.mode == "rail";
		const ImGuiKey direction = analog ? (vertical ? ImGuiKey_GamepadLStickDown : ImGuiKey_GamepadLStickRight)
				: (vertical ? ImGuiKey_GamepadDpadDown : ImGuiKey_GamepadDpadRight);
		io.AddKeyEvent(direction, true);
		renderFrame(away, false);
		io.AddKeyEvent(direction, false);
		renderFrame(away, false);
		renderFrame(away, false);
		io.AddKeyEvent(ImGuiKey_GamepadFaceDown, true);
		EXPECT_EQ(renderFrame(away, false), 1);
		io.AddKeyEvent(ImGuiKey_GamepadFaceDown, false);
		renderFrame(away, false);
	}
}

TEST_F(ThemeLibraryTest, GamepadConfirmsTheExplicitPlayButtonInEveryBundledLayout)
{
	auto& io = ImGui::GetIO();
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
	io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
	windowSize = ImVec2(1400, 800);
	io.DisplaySize = windowSize;
	const auto root = std::filesystem::path(FLYCAST_TEST_FILES) / "../../themes";
	for (const auto& directory : std::filesystem::directory_iterator(root))
	{
		if (!directory.is_directory()) continue;
		const themes::Theme theme = themes::load(directory.path().string());
		for (const auto& authored : theme.layouts)
		{
			SCOPED_TRACE(theme.id + "/" + authored.id);
			layout = authored;
			layout.id = theme.id + "-controller-controls-" + authored.id;
			layout.attract.idleSeconds = 0;
			layout.launchSeconds = 0;
			layout.elements.erase(std::remove_if(layout.elements.begin(), layout.elements.end(), [](const themes::Element& e) {
				return e.type == "artwork" || e.type == "image";
			}), layout.elements.end());
			// Isolate the required launch control from optional artwork/favourite controls.
			for (auto& element : layout.elements) element.buttonImage.clear();
			const ImVec2 away(-1, -1);
			renderFrame(away, false);
			renderFrame(away, false);
			ASSERT_NE(itemIds[0], 0u);
			ImGui::SetFocusID(itemIds[0], browserWindow);
			renderFrame(away, false);
			// Confirm the real focused control, rather than bypassing it through
			// a test-only launch call.
			ImGuiID playId = 0;
			ImGuiWindow* playWindow = nullptr;
			for (size_t i = 0; i < layout.elements.size(); ++i)
				if (layout.elements[i].type == "button" && layout.elements[i].action == "activate")
				{
					const ImGuiID scope = ImHashStr(("theme-action-" + std::to_string(i)).c_str(), 0, browserWindow->ParentWindow->ID);
					const ImGuiID childId = ImHashStr("##action", 0, scope);
					for (auto* child : browserWindow->ParentWindow->DC.ChildWindows)
						if (child->ChildId == childId) { playWindow = child; playId = child->GetID("###control"); }
				}
			ASSERT_NE(playWindow, nullptr);
			ImGui::SetFocusID(playId, playWindow);
			ImGui::SetNavCursorVisible(true);
			renderFrame(away, false);
			io.AddKeyEvent(ImGuiKey_GamepadFaceDown, true);
			EXPECT_EQ(renderFrame(away, false), 0);
			io.AddKeyEvent(ImGuiKey_GamepadFaceDown, false);
			renderFrame(away, false);
			io.AddKeyEvent(ImGuiKey_GamepadFaceRight, true);
			EXPECT_EQ(renderFrame(away, false), -1);
			io.AddKeyEvent(ImGuiKey_GamepadFaceRight, false);
			renderFrame(away, false);
		}
	}
}

TEST_F(ThemeLibraryTest, PocketAndDemoFitCompleteGameInformationWithoutScrollbarsInBothOrientations)
{
	items[0].metadata = {{"system", "Dreamcast"}, {"developer", "Sonic Team"}, {"publisher", "Sega"},
		{"genre", "Action / Adventure"}, {"players", "1-4"}, {"releaseDate", "2000-12-15"},
		{"region", "USA / Europe"}, {"format", "CHD"}, {"productId", "MK-51000"},
		{"playTime", "12h 34m"}, {"lastPlayed", "2026-10-31"}, {"size", "495 MB"}};
	for (int i = 0; i < 7; ++i)
		items[0].metadata["description"] += "Explore a detailed world, meet its characters, and discover a new adventure. Play alone or bring friends along for the journey. ";
	for (const char* themeId : {"pocket-dimension", "demo-disc"})
	{
		const auto theme = themes::load(std::string(FLYCAST_TEST_FILES) + "/../../themes/" + themeId);
		for (const auto& authored : theme.layouts)
		{
			SCOPED_TRACE(authored.id);
			layout = authored;
			layout.id += "-complete-info";
			layout.attract.idleSeconds = 0;
			windowSize = ImVec2(authored.id.find("portrait") == std::string::npos ? 1400.f : 800.f,
					authored.id.find("portrait") == std::string::npos ? 800.f : 1400.f);
			ImGui::GetIO().DisplaySize = windowSize;
			layout.elements.erase(std::remove_if(layout.elements.begin(), layout.elements.end(), [](const themes::Element& e) {
				return e.type == "artwork" || e.type == "image";
			}), layout.elements.end());
			for (auto& element : layout.elements) element.buttonImage.clear();
			for (const auto& element : layout.elements)
				if (element.type == "details")
				{
					EXPECT_NE(std::find(element.fields.begin(), element.fields.end(), "description"), element.fields.end());
				}
			renderFrame(ImVec2(-1, -1), false);
			renderFrame(ImVec2(-1, -1), false);
			ImGuiWindow* pane = nullptr;
			for (auto* window : GImGui->Windows)
				if (window->Active && std::string(window->Name).find("##details_") != std::string::npos) pane = window;
			ASSERT_NE(pane, nullptr);
			EXPECT_TRUE(pane->Flags & ImGuiWindowFlags_NoScrollbar);
			EXPECT_FLOAT_EQ(pane->ScrollMax.y, 0.f);
			EXPECT_LE(pane->ContentSize.y, pane->InnerRect.GetHeight());
			EXPECT_GE(pane->StateStorage.GetFloat(pane->GetID("fittedFontSize")), 9.f);
		}
	}
}

TEST_F(ThemeLibraryTest, DiscOrbitSynopsisStaysFixedAndPlayRemainsReachable)
{
	const auto theme = themes::load(std::string(FLYCAST_TEST_FILES) + "/../../themes/disc-orbit");
	layout = theme.layouts[0];
	layout.id += "-synopsis";
	layout.elements.erase(std::remove_if(layout.elements.begin(), layout.elements.end(), [](const themes::Element& e) {
		return e.type == "artwork" || e.type == "image";
	}), layout.elements.end());
	ImGui::GetIO().MouseSource = ImGuiMouseSource_TouchScreen;
	windowSize = ImVec2(1400, 800);
	ImGui::GetIO().DisplaySize = windowSize;
	items[0].metadata["description"] = std::string(10000, 'A');
	renderFrame(ImVec2(-1, -1), false);
	renderFrame(ImVec2(-1, -1), false);
	ImGuiWindow* pane = nullptr;
	for (auto* window : GImGui->Windows)
		if (window->Active && std::string(window->Name).find("##details_") != std::string::npos) pane = window;
	ASSERT_NE(pane, nullptr);
	EXPECT_FLOAT_EQ(pane->ScrollMax.y, 0.f);
	const ImVec2 point = pane->InnerRect.GetCenter();
	renderFrame(point, false);
	renderFrame(point, true);
	renderFrame(point - ImVec2(0, 25), true);
	renderFrame(point - ImVec2(0, 50), true);
	renderFrame(point - ImVec2(0, 50), false);
	renderFrame(ImVec2(-1, -1), false);
	EXPECT_FLOAT_EQ(pane->Scroll.y, 0.f);
	const ImVec2 play = canvasOrigin + ImVec2(canvasSize.x * 0.5f, canvasSize.y * 0.96f);
	renderFrame(play, false);
	renderFrame(play, true);
	EXPECT_EQ(renderFrame(play, false), 0);
	items.erase(items.begin());
	renderFrame(ImVec2(-1, -1), false);
	renderFrame(ImVec2(-1, -1), false);
	EXPECT_FLOAT_EQ(pane->Scroll.y, 0.f);
}

TEST_F(ThemeLibraryTest, EveryBundledLayoutDrawsTheMatchingBiosArtwork)
{
	const std::filesystem::path repository = std::filesystem::path(FLYCAST_TEST_FILES) / "../..";
	const std::array<std::string, 3> artworkPaths{
		(repository / "resources/picture/dreamcast_logo_grey.jpg").string(),
		(repository / "resources/picture/dreamcast_bios_disc.png").string(),
		(repository / "resources/picture/dreamcast_bios_spine.png").string()
	};
	for (const auto& path : artworkPaths)
		ASSERT_TRUE(std::filesystem::is_regular_file(path));
	class BiosArtworkDriver : public ImGuiDriver
	{
	public:
		explicit BiosArtworkDriver(const std::array<std::string, 3>& paths) : ImGuiDriver(false), paths(paths)
		{
			updateAspectRatio(1, 1.f);
			updateAspectRatio(2, 1.f);
			updateAspectRatio(3, 1360.f / 128.f);
		}
		void newFrame() override {}
		void renderDrawData(ImDrawData*, bool) override {}
		void present() override {}
		ImTextureID getTexture(const std::string& name) override
		{
			for (size_t i = 0; i < paths.size(); ++i)
				if (name.compare(0, paths[i].size(), paths[i]) == 0)
					return static_cast<ImTextureID>(i + 1);
			// Package decoration stays available without starting the asynchronous image loader.
			return 4;
		}
		ImTextureID updateTexture(const std::string& name, const u8*, int, int, bool) override { return getTexture(name); }
		void deleteTexture(const std::string&) override {}
	private:
		const std::array<std::string, 3> paths;
	};
	struct RestoreDriver
	{
		std::unique_ptr<ImGuiDriver> previous;
		~RestoreDriver() { imguiDriver = std::move(previous); }
	} restoreDriver{std::move(imguiDriver)};
	imguiDriver = std::make_unique<BiosArtworkDriver>(artworkPaths);
	items.resize(1);
	items[0].id = "bios";
	items[0].title = "Dreamcast BIOS";
	items[0].image = artworkPaths[0];
	items[0].isGame = false;
	items[0].canFavourite = false;
	items[0].metadata = {
		{"title", items[0].title}, {"format", "BIOS"},
		{"artwork.cover", artworkPaths[0]}, {"artwork.disc", artworkPaths[1]},
		{"artwork.physical", artworkPaths[1]}, {"artwork.spine", artworkPaths[2]}
	};
	const auto expectArtwork = [&](bool expectedDisc, bool expectedSpine) {
		std::array<bool, 3> drawn{};
		for (const ImGuiWindow* window : GImGui->Windows)
			if (window->Active)
				for (const ImDrawCmd& command : window->DrawList->CmdBuffer)
					// Only inspect explicit image handles. The headless font atlas is not uploaded to a GPU.
					if (command.ElemCount > 0 && command.TexRef._TexData == nullptr)
						for (size_t i = 0; i < drawn.size(); ++i)
							if (command.GetTexID() == static_cast<ImTextureID>(i + 1))
								drawn[i] = true;
		EXPECT_TRUE(drawn[0]) << "Missing BIOS cover or authored cover fallback";
		EXPECT_EQ(expectedDisc, drawn[1]) << "BIOS disc binding";
		EXPECT_EQ(expectedSpine, drawn[2]) << "BIOS spine binding";
	};
	int themesChecked = 0, layoutsChecked = 0;
	for (const auto& directory : std::filesystem::directory_iterator(repository / "themes"))
	{
		if (!std::filesystem::is_regular_file(directory.path() / "theme.json")) continue;
		const auto theme = themes::load(directory.path().string());
		++themesChecked;
		for (const auto& authored : theme.layouts)
		{
			SCOPED_TRACE(theme.id + "/" + authored.id);
			++layoutsChecked;
			layout = authored;
			layout.attract.idleSeconds = 0;
			stateLayoutId = "bios-" + theme.id + "/" + authored.id;
			windowSize = authored.id.find("portrait") == std::string::npos ? ImVec2(1400, 800) : ImVec2(800, 1400);
			ImGui::GetIO().DisplaySize = windowSize;
			renderFrame(ImVec2(-1, -1), false);
			expectArtwork(theme.id == "demo-disc" || theme.id == "disc-orbit" || theme.id == "preview-fanart-disc",
					theme.id == "preview-cd-rack");
			if (theme.id == "pocket-dimension")
			{
				SCOPED_TRACE("initial disc preview");
				// BIOS disc metadata must already be available when preview selection is validated.
				layout.previewSource = "disc";
				stateLayoutId += "-disc-preview";
				renderFrame(ImVec2(-1, -1), false);
				expectArtwork(true, false);
			}
		}
	}
	EXPECT_EQ(themesChecked, 8);
	EXPECT_EQ(layoutsChecked, 11);
}

TEST_F(ThemeLibraryTest, EveryBundledLibraryFitsSmallAndLargeViewportsAtAllLibraryScales)
{
	const std::filesystem::path themeRoot = std::filesystem::path(FLYCAST_TEST_FILES) / "../../themes";
	const auto biosArt = (themeRoot / "../resources/picture/dreamcast_logo_grey.jpg").lexically_normal().string();
	ASSERT_TRUE(std::filesystem::is_regular_file(biosArt));
	class MatrixArtworkDriver : public ImGuiDriver
	{
	public:
		MatrixArtworkDriver() : ImGuiDriver(false) { updateAspectRatio(1, 1.f); }
		void newFrame() override {}
		void renderDrawData(ImDrawData*, bool) override {}
		void present() override {}
		ImTextureID getTexture(const std::string&) override { return 1; }
		ImTextureID updateTexture(const std::string&, const u8*, int, int, bool) override { return 1; }
		void deleteTexture(const std::string&) override {}
	};
	struct RestoreDriver
	{
		std::unique_ptr<ImGuiDriver> previous;
		~RestoreDriver() { imguiDriver = std::move(previous); }
	} restoreDriver{std::move(imguiDriver)};
	imguiDriver = std::make_unique<MatrixArtworkDriver>();
	items[0].image = biosArt;
	const std::array<ImVec2, 4> sizes{{{360, 260}, {420, 780}, {960, 360}, {1280, 720}}};
	items[0].metadata = {{"title", "A long game title with multiple words"}, {"developer", "A development studio"},
			{"publisher", "A publisher"}, {"genre", "Action and adventure"}, {"players", "1–4 players"}};
	for (int i = 0; i < 12; ++i)
		items[0].metadata["description"] += "An adventurer travels across the world and meets new characters. ";
	for (const auto& directory : std::filesystem::directory_iterator(themeRoot))
	{
		if (!std::filesystem::is_regular_file(directory.path() / "theme.json")) continue;
		const auto theme = themes::load(directory.path().string());
		for (const auto& authored : theme.layouts)
		{
			if (authored.screen != "library") continue;
			for (const ImVec2 size : sizes)
			{
				SCOPED_TRACE(theme.id + "/" + authored.id + " at " + std::to_string(size.x) + "x" + std::to_string(size.y));
				windowSize = ImGui::GetIO().DisplaySize = size;
				layout = themes::responsiveLayout(theme, authored, size.x / size.y);
				layout.attract.idleSeconds = 0;
				stateLayoutId = "fixed-viewport-" + theme.id + "/" + layout.id;
				const ImVec2 away(-1, -1);
				for (float scale : {0.5f, 1.f, 2.f})
				{
					iconScale = scale;
					renderFrame(away, false);
					ImGuiWindow* root = ImGui::FindWindowByName("Theme Library");
					ASSERT_NE(root, nullptr);
					const ImGuiID formerPaneId = root->GetID("##themeLibraryDetails");
					const auto checkArtwork = [&](const ImGuiWindow& window) {
						for (const ImDrawCmd& command : window.DrawList->CmdBuffer)
							if (command.ElemCount && command.TexRef._TexData == nullptr && command.GetTexID() == 1)
							{
								EXPECT_GE(command.ClipRect.x, 0.f);
								EXPECT_GE(command.ClipRect.y, 0.f);
								EXPECT_LE(command.ClipRect.z, size.x);
								EXPECT_LE(command.ClipRect.w, size.y);
							}
					};
					checkArtwork(*root);
					for (const ImGuiWindow* pane : root->DC.ChildWindows)
					{
						EXPECT_NE(pane->ChildId, formerPaneId);
						checkArtwork(*pane);
						if (std::string(pane->Name).find("##details_") == std::string::npos) continue;
						EXPECT_EQ(pane->Flags & ImGuiWindowFlags_NoInputs, ImGuiWindowFlags_NoInputs);
						EXPECT_FLOAT_EQ(pane->ScrollMax.y, 0.f);
						EXPECT_GE(pane->Pos.x + 1.f, canvasOrigin.x);
						EXPECT_GE(pane->Pos.y + 1.f, canvasOrigin.y);
						EXPECT_LE(pane->Pos.x + pane->Size.x, canvasOrigin.x + canvasSize.x + 1.f);
						EXPECT_LE(pane->Pos.y + pane->Size.y, canvasOrigin.y + canvasSize.y + 1.f);
					}
				}
			}
		}
	}
}

TEST_F(ThemeLibraryTest, EmptyFolderPromptIsCenteredInsideEveryBundledGameBrowserWithoutAPanel)
{
	items.clear();
	ImGui::GetStyle().Colors[ImGuiCol_Text] = ImVec4(0.12f, 0.23f, 0.34f, 1.f);
	const ImU32 textColor = ImGui::GetColorU32(ImGuiCol_Text);
	int themesChecked = 0;
	for (const auto& directory : std::filesystem::directory_iterator(std::string(FLYCAST_TEST_FILES) + "/../../themes"))
	{
		if (!std::filesystem::is_regular_file(directory.path() / "theme.json")) continue;
		const auto theme = themes::load(directory.path().u8string());
		++themesChecked;
		for (const auto& authored : theme.layouts)
		{
			SCOPED_TRACE(theme.id + "/" + authored.id);
			layout = authored;
			layout.id += "-empty-folder";
			layout.attract.idleSeconds = 0;
			windowSize = authored.id.find("portrait") == std::string::npos ? ImVec2(1400, 800) : ImVec2(800, 1400);
			ImGui::GetIO().DisplaySize = windowSize;
			layout.elements.erase(std::remove_if(layout.elements.begin(), layout.elements.end(), [](const themes::Element& element) {
				return element.type == "image" || element.type == "artwork";
			}), layout.elements.end());
			for (auto& element : layout.elements) element.buttonImage.clear();
			ImGuiID folderButton = 0;
			bool requestedFolder = false;
			const auto emptyBrowser = [&] {
				const auto* browser = ImGui::GetCurrentWindow();
				EXPECT_NE(std::string(browser->Name).find("##themeLibraryBrowser"), std::string::npos);
				EXPECT_TRUE(browser->Flags & ImGuiWindowFlags_NoBackground);
				EXPECT_EQ(ImGui::GetColorU32(ImGuiCol_Text), textColor);
				const ImVec2 available = ImGui::GetContentRegionAvail();
				const ImVec2 center = ImGui::GetCursorScreenPos() + available * 0.5f;
				requestedFolder = drawEmptyLibraryPrompt();
				EXPECT_NEAR((ImGui::GetItemRectMin().x + ImGui::GetItemRectMax().x) * 0.5f, center.x, 2.f);
				EXPECT_NEAR((ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f, center.y, 2.f);
				EXPECT_LE(ImGui::GetItemRectSize().x, available.x + 2.f);
				EXPECT_LE(ImGui::GetItemRectSize().y, available.y + 2.f);
				EXPECT_TRUE(browser->DC.ChildWindows.empty());
				folderButton = ImHashStr(i18n::T("Add Game Folder"), 0, ImGui::GetID("empty"));
			};
			renderFrame(ImVec2(-1, -1), false, emptyBrowser);
			renderFrame(ImVec2(-1, -1), false, emptyBrowser);
			ASSERT_NE(folderButton, 0u);
			ImGui::ActivateItemByID(folderButton);
			EXPECT_EQ(renderFrame(ImVec2(-1, -1), false, emptyBrowser), -1);
			EXPECT_TRUE(requestedFolder);
		}
	}
	EXPECT_EQ(themesChecked, 8);
}

TEST_F(ThemeLibraryTest, ConfiguredFolderShowsScanProgressUntilTheEmptyScanFinishes)
{
	items.clear();
	layout.id = "configured-empty-scan";
	layout.browser = {0, 0, 1, 1};
	auto promptText = [&](bool hasContentPath, bool scanning) {
		std::string text;
		renderFrame(ImVec2(-1, -1), false, [&] {
			ImGui::LogToBuffer(0);
			EXPECT_FALSE(drawEmptyLibraryPrompt(hasContentPath, scanning));
			text = ImGui::GetCurrentContext()->LogBuffer.c_str();
			ImGui::LogFinish();
		});
		return text;
	};
	const std::string scanning = promptText(true, true);
	EXPECT_NE(scanning.find(i18n::T("Scanning for games...")), std::string::npos);
	EXPECT_EQ(scanning.find(i18n::T("Add Game Folder")), std::string::npos);
	const std::string completed = promptText(true, false);
	EXPECT_NE(completed.find(i18n::T("No games found")), std::string::npos);
	EXPECT_NE(completed.find(i18n::T("Add Game Folder")), std::string::npos);
	const std::string unconfigured = promptText(false, true);
	EXPECT_NE(unconfigured.find(i18n::T("Your game list is empty")), std::string::npos);
	EXPECT_NE(unconfigured.find(i18n::T("Add Game Folder")), std::string::npos);
}
