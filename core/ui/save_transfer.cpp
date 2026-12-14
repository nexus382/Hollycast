// Portions Copyright 2026 The Hollycast Authors
// SPDX-License-Identifier: GPL-2.0-or-later
#include "save_transfer.h"

#include "gui_util.h"
#include "emulator.h"
#include "save_transfer_storage.h"
#include "settings.h"
#include "game_scanner.h"
#include "imgui_stdlib.h"
#include "save_transfer_lan.h"
#include "oslib/storage.h"
#include "serialize.h"
#include "stdclass.h"
#ifdef HOLLYCAST_HAVE_SAVE_INTERNET
#include "save_transfer_internet.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace save_transfer
{
namespace
{
constexpr const char *popup = "Transfer Saves###SaveTransfer";
constexpr const char *picker = "##SaveTransferPicker";
enum class Mode { Export, Import };
enum class Method { File, Local, Internet };
enum class Operation { Preview, Export, Import, Send, InternetShare, InternetDownload };

struct Row
{
	Entry entry;
	std::string destination;
	bool selected = false;
	bool conflict = false;
	bool incompatible = false;
	std::optional<std::string> newVmuName = std::nullopt;
	bool useFreeStateSlot = false;
	bool duplicateName = false;

	bool keepBoth() const { return newVmuName.has_value() || useFreeStateSlot; }
	bool replaces() const { return selected && conflict && !keepBoth(); }
};

struct Result
{
	std::vector<Row> preview;
	std::unique_ptr<hostfs::AtomicFile> stagedInput;
	std::string error;
	std::string outputName;
	std::string importedNames;
	size_t imported = 0;
	bool incompleteScan = false;
};

Mode mode = Mode::Export;
Method method = Method::File;
std::atomic<bool> transferCancelled{false};
bool incompleteScan = false;
bool openRequested = false;
bool pickerPending = false;
bool closeAfterDiscard = false;
bool useFilePicker = false;
Operation operation = Operation::Preview;
unsigned importGeneration = 0;
std::vector<Row> rows;
std::string bundlePath;
std::unique_ptr<hostfs::AtomicFile> stagedInput;
std::string message;
std::mutex pickerMutex;
std::optional<std::string> pickedPath;
#ifdef HOLLYCAST_HAVE_SAVE_INTERNET
// Keep progress alive until the worker future has joined, including on shutdown.
std::unique_ptr<internet::Progress> internetProgress;
std::string internetCode;
#endif
std::future<Result> pending;
#ifdef HAVE_SAVE_TRANSFER_LAN
std::unique_ptr<hostfs::AtomicFile> receivingBundle;
std::unique_ptr<lan::Receiver> receiver;
std::string receiverCode;
size_t receiveAddress = 0;
#endif

std::vector<std::string> gamePaths()
{
	std::lock_guard<std::mutex> lock(scanner.get_mutex());
	std::vector<std::string> paths;
	for (const auto& game : scanner.get_game_list())
		if (!game.device)
			paths.push_back(game.path);
	return paths;
}

std::string uniqueSuffix()
{
	return std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
			std::chrono::system_clock::now().time_since_epoch()).count());
}

std::unique_ptr<hostfs::File> openRead(const std::string& path)
{
	std::unique_ptr<hostfs::File> file(hostfs::storage().openFile(path, "rb"));
	if (!file)
		throw std::runtime_error(T("Could not open the selected file."));
	return file;
}

void finishWrite(hostfs::File& file)
{
	if (!file.flush() || !file.close())
		throw std::runtime_error(T("Could not finish writing the file."));
}

void copyFile(hostfs::File& source, hostfs::File& output)
{
	std::array<char, 64 * 1024> buffer;
	uint64_t remaining = 0x7fffffff;
	while (const auto size = source.read(buffer.data(), 1, buffer.size()))
	{
		if (size > remaining || output.write(buffer.data(), 1, size) != size)
			throw std::runtime_error(T("Could not copy the complete file."));
		remaining -= size;
	}
	if (source.error())
		throw std::runtime_error(T("Could not read the complete file."));
	finishWrite(output);
}

std::unique_ptr<hostfs::AtomicFile> stageBundle()
{
	auto staged = std::make_unique<hostfs::AtomicFile>(hostfs::storage(),
			get_writable_data_path("transfer-" + uniqueSuffix() + ".hollysave"));
	if (!staged->file())
		throw std::runtime_error(T("Could not create a temporary transfer file. Check free space and write access to your data folder."));
	return staged;
}

bool incompatibleState(hostfs::File& file, const Entry& entry)
{
	if (!isStateName(entry.name) || entry.size < 24)
		return false; // Older states may have no metadata header.
	std::array<unsigned char, 24> header;
	if (file.seek(entry.offset, SEEK_SET) != 0 || file.read(header.data(), 1, header.size()) != header.size())
		throw std::runtime_error(T("Could not read the save state header."));
	if (std::memcmp(header.data(), "FLYSAVE1", 8) != 0)
		return false;
	const uint32_t version = header[16] | (uint32_t(header[17]) << 8)
			| (uint32_t(header[18]) << 16) | (uint32_t(header[19]) << 24);
	return version < Deserializer::V42 || version > Deserializer::Current;
}

Result inspect(const std::string& path, const std::vector<std::string>& games,
		std::unique_ptr<hostfs::AtomicFile> received)
{
	Result result;
	result.stagedInput = std::move(received);
	auto input = openRead(path);
	if (input->size() < 0)
	{
		// Some Android document providers expose a pipe. Keep a seekable copy
		// for the preview and the subsequent confirmed import.
		result.stagedInput = stageBundle();
		std::unique_ptr<hostfs::File> output(result.stagedInput->takeFile());
		copyFile(*input, *output);
		input = openRead(result.stagedInput->temporaryPath());
	}
	const Locations locations(games);
	for (auto& entry : readBundle(*input))
	{
		if (isStateName(entry.name))
			entry.name = locations.localStateName(entry.name);
		auto destination = locations.destinationFor(entry);
		const bool conflict = locations.destinationExists(entry);
		const bool incompatible = incompatibleState(*input, entry);
		result.preview.push_back({std::move(entry), std::move(destination), !incompatible,
				conflict, incompatible});
	}
	return result;
}

std::vector<Entry> exportEntries(const std::vector<Row>& selected)
{
	std::vector<Entry> entries;
	entries.reserve(selected.size());
	for (const auto& row : selected)
		entries.push_back(row.entry);
	return entries;
}

std::unique_ptr<hostfs::AtomicFile> stageSelection(const std::vector<Row>& selected)
{
	auto staged = stageBundle();
	std::unique_ptr<hostfs::File> output(staged->takeFile());
	writeBundle(*output, exportEntries(selected));
	finishWrite(*output);
	return staged;
}

#ifdef HAVE_SAVE_TRANSFER_LAN
Result sendSaves(const std::string& code, const std::vector<Row>& selected)
{
	lan::validateCode(code);
	auto staged = stageSelection(selected);
	auto input = openRead(staged->temporaryPath());
	lan::send(code, *input, transferCancelled);
	return {};
}
#endif

Result exportSaves(const std::string& path, const std::vector<Row>& selected)
{
	Result result;
	auto& storage = hostfs::storage();
	result.outputName = "Hollycast-saves-" + uniqueSuffix() + ".hollysave";
	const auto destination = storage.getSubPath(path, result.outputName);
	hostfs::AtomicFile staged(storage, destination);
	if (!staged.file())
		throw std::runtime_error(T("Could not create an export in this folder."));
	{
		std::unique_ptr<hostfs::File> output(staged.takeFile());
		writeBundle(*output, exportEntries(selected));
		finishWrite(*output);
	}
	if (!staged.publishNew())
		throw std::runtime_error(T("Could not save the export without replacing a file."));
	return result;
}

Result importSaves(const std::string& path, const std::vector<Row>& selected,
		const std::vector<std::string>& games, std::unordered_set<std::string> reserved)
{
	Result result;
	try {
		auto input = openRead(path);
		auto& storage = hostfs::storage();
		const Locations locations(games);
		// Reserve fixed destinations first. An alternate slot must never take
		// the place of a different state arriving in the same batch.
		std::vector<std::string> targets;
		targets.reserve(selected.size());
		for (const auto& row : selected)
		{
			auto& name = targets.emplace_back(row.newVmuName.value_or(row.entry.name));
			if (row.useFreeStateSlot)
				continue;
			if (row.newVmuName && (!isVmuName(row.entry.name) || !isVmuName(name) || name == row.entry.name))
				throw std::runtime_error(T("Enter a different VMU filename ending in .bin or .vmu."));
			auto key = name;
			string_tolower(key);
			if (!reserved.insert(key).second)
				throw std::runtime_error(T("Another save in this bundle uses that name. Choose a different name."));
		}
		for (size_t i = 0; i < selected.size(); ++i)
		{
			const auto& row = selected[i];
			if (row.useFreeStateSlot)
			{
				targets[i] = locations.freeStateSlotName(row.entry, reserved);
				if (targets[i].empty())
					throw std::runtime_error(row.entry.name + "\n" + T("No free manual slot found. Check that the game is in your library and has an unused slot."));
				auto key = targets[i];
				string_tolower(key);
				reserved.insert(key);
			}
			else if (row.newVmuName)
			{
				Entry target = row.entry;
				target.name = targets[i];
				if (locations.destinationExists(target))
					throw std::runtime_error(target.name + "\n" + T("A save already uses this name. Choose a different VMU name."));
			}
		}
		for (size_t i = 0; i < selected.size(); ++i)
		{
			const auto& row = selected[i];
			Entry target = row.entry;
			target.name = targets[i];
			const auto destination = locations.destinationFor(target);
			const bool exists = storage.exists(destination);
			if ((!row.keepBoth() && destination != row.destination)
					|| ((!row.conflict || row.keepBoth()) && (exists || locations.destinationExists(target))))
				throw std::runtime_error(T("A destination changed. Reopen the bundle to review conflicts."));
			const bool replace = row.replaces() && exists;
			if (replace && isVmuName(target.name) && storage.getFileInfo(destination).size != 128 * 1024)
				throw std::runtime_error(T("The existing file is not a 128 KiB VMU. Import under another name."));
			hostfs::AtomicFile staged(storage, destination);
			if (!staged.file())
			{
#if defined(_WIN32) && !defined(TARGET_UWP)
				if (replace)
					throw std::runtime_error(T("Windows could not prepare a replacement for this save. Check its file permissions or use another destination."));
#endif
				throw std::runtime_error(T("Could not stage the imported save."));
			}
			{
				std::unique_ptr<hostfs::File> output(staged.takeFile());
				extractEntry(*input, row.entry, *output);
				finishWrite(*output);
			}
			if (replace && isVmuName(target.name))
			{
				const auto card = backupVmu(destination, reserved);
				if (card.empty())
					throw std::runtime_error(T("Could not back up the VMU. The existing card was kept."));
				result.importedNames += "\n" + std::string(T("VMU backup: ")) + card;
			}
			const bool published = !replace ? staged.publishNew()
					: isStateName(target.name) ? dc_replaceImportedState(staged, destination, target.name)
					: staged.publish();
			if (!published)
				throw std::runtime_error(T("Could not safely store the imported save."));
			++result.imported;
			if (row.keepBoth())
				result.importedNames += "\n" + target.name;
		}
	} catch (const std::exception& error) {
		result.error = error.what();
	}
	return result;
}

void setMode(Mode next)
{
	mode = next;
	incompleteScan = false;
	message.clear();
	bundlePath.clear();
	stagedInput.reset();
	rows.clear();
	if (mode == Mode::Export)
	{
		operation = Operation::Preview;
		pending = std::async(std::launch::async, [](const std::vector<std::string>& games) {
			Result result;
			std::unordered_map<std::string, size_t> first;
			for (auto& entry : Locations(games).listSaves(result.incompleteScan))
			{
				auto key = entry.name;
				string_tolower(key);
				const auto [it, inserted] = first.emplace(key, result.preview.size());
				result.preview.push_back({std::move(entry), {}});
				if (!inserted)
					result.preview[it->second].duplicateName = result.preview.back().duplicateName = true;
			}
			return result;
		}, gamePaths());
	}
}

bool onPicked(bool cancelled, const std::string& path)
{
	std::lock_guard<std::mutex> lock(pickerMutex);
	pickedPath = cancelled ? std::string() : path;
	return true;
}

void pickFile()
{
	pickerPending = true;
#if defined(__ANDROID__)
	const bool importing = mode == Mode::Import;
	const auto result = select_storage_popup(!importing, !importing,
			importing ? T("Open save bundle") : T("Choose an export folder"), onPicked,
			importing ? "*/*" : "");
	if (result == StoragePopupResult::Supported)
		return;
	if (result == StoragePopupResult::CallbackAlreadySet)
	{
		pickerPending = false;
		message = T("Close the other file picker before continuing.");
		return;
	}
#endif
	useFilePicker = true;
	ImGui::OpenPopup(picker);
}

std::vector<Row> selectedRows()
{
	std::vector<Row> selected;
	for (const auto& row : rows)
		if (row.selected)
			selected.push_back(row);
	return selected;
}

void previewBundle(std::string path, std::unique_ptr<hostfs::AtomicFile> received = {})
{
	rows.clear();
	stagedInput.reset();
	bundlePath = std::move(path);
	operation = Operation::Preview;
	pending = std::async(std::launch::async, inspect, bundlePath, gamePaths(), std::move(received));
}

#ifdef HOLLYCAST_HAVE_SAVE_INTERNET
void drawInternetProgress()
{
	auto& progress = *internetProgress;
	using internet::Stage;
	switch (progress.stage.load())
	{
	case Stage::Preparing:
		ImGui::TextUnformatted(T("Preparing saves…"));
		break;
	case Stage::Connecting:
		ImGui::TextUnformatted(T("Connecting to the save relay…"));
		break;
	case Stage::Waiting:
	{
		ImGui::TextWrapped("%s", T("On the other device, choose Receive / Import, then Internet. Enter this code within 5 minutes."));
		const unsigned number = progress.code;
		ImGui::Text("%04u %04u", number / 10000, number % 10000);
		if (ImGui::Button(T("Copy code")))
		{
			char code[9];
			std::snprintf(code, sizeof(code), "%08u", number);
#ifdef __ANDROID__
			os_CopySensitiveTextToClipboard(code);
#else
			ImGui::SetClipboardText(code);
#endif
			message = T("Code copied.");
		}
		if (!message.empty())
		{
			ImGui::SameLine();
			ImGui::TextUnformatted(message.c_str());
		}
		break;
	}
	case Stage::Pairing:
		ImGui::TextUnformatted(T("Securing the connection…"));
		break;
	case Stage::Verify:
		ImGui::TextWrapped("%s", T("Compare this number on both devices. If the numbers differ or you don't know the other person, cancel."));
		ImGui::Text("%06u", progress.verification.load());
		if (progress.approved)
			ImGui::TextWrapped("%s", T("Waiting for confirmation on the other device…"));
		else if (ImGui::Button(mode == Mode::Export ? T("Numbers match. Send saves") : T("Numbers match. Receive saves")))
			progress.approved = true;
		break;
	case Stage::Transferring:
	{
		ImGui::TextUnformatted(mode == Mode::Export ? T("Sending saves…") : T("Receiving saves…"));
		const auto total = progress.total.load();
		if (total)
			ImGui::ProgressBar(float(progress.completed.load()) / total, ImVec2(-1, 0));
		break;
	}
	case Stage::Checking:
		ImGui::TextUnformatted(T("Checking the downloaded saves…"));
		break;
	}
}

Result downloadSaves(const std::string& code, const std::vector<std::string>& games)
{
	auto staged = stageBundle();
	{
		std::unique_ptr<hostfs::File> output(staged->takeFile());
		internet::download(code, *output, *internetProgress, transferCancelled);
	}
	const auto path = staged->temporaryPath();
	return inspect(path, games, std::move(staged));
}
#endif

#ifdef HAVE_SAVE_TRANSFER_LAN
void stopReceiving()
{
	receiver.reset();
	receivingBundle.reset();
}

void checkIncoming()
{
	if (!receiver || !receiver->ready())
		return;
	try {
		receiver->finish();
		receiver.reset();
		const auto path = receivingBundle->temporaryPath();
		previewBundle(path, std::move(receivingBundle));
		message = T("Transfer received. Review the saves before importing.");
	} catch (const std::exception& error) {
		stopReceiving();
		message = error.what();
	}
}

void drawReceive()
{
	if (receiver)
	{
		ImGui::TextWrapped("%s", T("On the other device, choose Send, then Local network. Paste this code within 5 minutes."));
		const auto& codes = receiver->codes();
		if (ImGui::BeginCombo(T("Receiver code"), codes[receiveAddress].c_str()))
		{
			for (size_t i = 0; i < codes.size(); ++i)
				if (ImGui::Selectable(codes[i].c_str(), receiveAddress == i))
					receiveAddress = i;
			ImGui::EndCombo();
		}
		if (ImGui::Button(T("Copy code")))
		{
#ifdef __ANDROID__
			os_CopySensitiveTextToClipboard(codes[receiveAddress].c_str());
#else
			ImGui::SetClipboardText(codes[receiveAddress].c_str());
#endif
			message = T("Local code copied.");
		}
		ImGui::SameLine();
		if (ImGui::Button(T("Cancel receive")))
		{
			stopReceiving();
			message.clear();
		}
	}
	else if (ImGui::Button(T("Get local code")))
	{
		try {
			message.clear();
			receivingBundle = stageBundle();
			receiver = std::make_unique<lan::Receiver>(std::unique_ptr<hostfs::File>(receivingBundle->takeFile()));
			receiveAddress = 0;
		} catch (const std::exception& error) {
			stopReceiving();
			message = error.what();
		}
	}
}
#endif

#if defined(HAVE_SAVE_TRANSFER_LAN) || defined(HOLLYCAST_HAVE_SAVE_INTERNET)
void codeInput(const char *label, std::string& code)
{
	ImGui::PushID(label);
	ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * .72f);
	if (ImGui::InputTextWithHint("##code", label, &code))
		message.clear();
	ImGui::SameLine();
	if (ImGui::Button(T("Paste")))
	{
		const char *text = ImGui::GetClipboardText();
		code = text ? trim_ws(text, " \r\n\t") : "";
		message = code.empty() ? T("Copy the code from the other device first.") : "";
	}
	ImGui::PopID();
}
#endif

void startImport()
{
	message.clear();
	operation = Operation::Import;
	// Keep unselected names available for a later import from this same bundle.
	std::unordered_set<std::string> reserved;
	for (const auto& row : rows)
		if (!row.selected && !row.incompatible)
		{
			auto name = row.entry.name;
			string_tolower(name);
			reserved.insert(std::move(name));
		}
	pending = std::async(std::launch::async, importSaves, bundlePath, selectedRows(), gamePaths(), std::move(reserved));
}

void checkOperation()
{
	if (!pending.valid() || pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
		return;
	try {
		auto result = pending.get();
#ifdef HOLLYCAST_HAVE_SAVE_INTERNET
		internetProgress.reset();
#endif
		if (operation == Operation::Preview || operation == Operation::InternetDownload)
		{
			if (operation == Operation::InternetDownload && transferCancelled)
			{
				message = T("Download cancelled.");
				return;
			}
			rows = std::move(result.preview);
			incompleteScan = result.incompleteScan;
			stagedInput = std::move(result.stagedInput);
			if (stagedInput)
				bundlePath = stagedInput->temporaryPath();
			if (operation == Operation::InternetDownload)
				message = T("Transfer received. Review the saves before importing.");
		}
#ifdef HOLLYCAST_HAVE_SAVE_INTERNET
		else if (operation == Operation::InternetShare)
			message = T("Download complete. Check the other device to finish importing.");
#endif
		else if (operation == Operation::Export)
			message = std::string(T("Exported")) + " " + result.outputName;
		else if (operation == Operation::Send)
			message = T("Sent. The receiving device can now review and import the saves.");
		else
		{
			char summary[96];
			std::snprintf(summary, sizeof(summary), T("Imported %zu save files."), result.imported);
			message = summary;
			message += result.importedNames;
			if (result.imported != 0)
				++importGeneration;
			// Remove only committed rows. Keep the bundle for skipped items
			// and retries, including one-time network transfers.
			size_t committed = result.imported;
			rows.erase(std::remove_if(rows.begin(), rows.end(), [&](const Row& row) {
				if (!row.selected || committed == 0)
					return false;
				--committed;
				return true;
			}), rows.end());
			if (rows.empty())
			{
				bundlePath.clear();
				stagedInput.reset();
			}
		}
		if (!result.error.empty())
			message += "\n" + result.error;
	} catch (const std::exception& error) {
#ifdef HOLLYCAST_HAVE_SAVE_INTERNET
		internetProgress.reset();
#endif
		message = error.what();
	}
}
}

void open()
{
	openRequested = true;
}

void stop()
{
	// Window close can skip the last draw. Cancel before joining the worker
	// so shutdown never waits for a pairing code or user confirmation.
	transferCancelled = true;
	if (pending.valid())
		pending = {};
#ifdef HOLLYCAST_HAVE_SAVE_INTERNET
	internetProgress.reset();
	internetCode.clear();
#endif
#ifdef HAVE_SAVE_TRANSFER_LAN
	stopReceiving();
#endif
	stagedInput.reset();
}

unsigned generation()
{
	return importGeneration;
}

void draw()
{
	if (openRequested)
	{
		openRequested = false;
#ifdef HAVE_SAVE_TRANSFER_LAN
		stopReceiving();
		receiverCode.clear();
#endif
		method = Method::File;
		setMode(Mode::Export);
		ImGui::OpenPopup(popup);
	}
	ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(.5f, .5f));
	ImGui::SetNextWindowSize(ImVec2(std::min(uiScaled(690.f), ImGui::GetIO().DisplaySize.x * .95f), 0), ImGuiCond_Always);
	ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(ImGui::GetIO().DisplaySize.x * .95f, ImGui::GetIO().DisplaySize.y * .95f));
	if (!ImGui::BeginPopupModal(popup, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
	{
#ifdef HOLLYCAST_HAVE_SAVE_INTERNET
		if (internetProgress)
			transferCancelled = true;
#endif
#ifdef HAVE_SAVE_TRANSFER_LAN
		stopReceiving();
#endif
		return;
	}
	checkOperation();
#ifdef HAVE_SAVE_TRANSFER_LAN
	checkIncoming();
	const bool receiving = receiver != nullptr;
#else
	constexpr bool receiving = false;
#endif
	std::optional<std::string> picked;
	{
		std::lock_guard<std::mutex> lock(pickerMutex);
		picked.swap(pickedPath);
	}
	if (picked)
	{
		pickerPending = false;
		useFilePicker = false;
		if (!picked->empty())
		{
			message.clear();
			if (mode == Mode::Export)
			{
				operation = Operation::Export;
				pending = std::async(std::launch::async, exportSaves, std::move(*picked), selectedRows());
			}
			else
				previewBundle(std::move(*picked));
		}
	}

	const bool busy = pending.valid() || pickerPending;
#ifdef HOLLYCAST_HAVE_SAVE_INTERNET
	const bool sharing = internetProgress != nullptr;
#else
	constexpr bool sharing = false;
#endif
	ImGui::BeginDisabled(busy || receiving || sharing);
	const bool reviewing = mode == Mode::Import && !rows.empty();
	if (reviewing)
	{
		ImGui::TextUnformatted(T("Review incoming saves"));
		ImGui::SameLine();
		if (ImGui::Button(T("Start over")))
		{
			closeAfterDiscard = false;
			ImGui::OpenPopup(T("Discard incoming saves?"));
		}
	}
	else
	{
		if (ImGui::RadioButton(T("Send / Export"), mode == Mode::Export) && mode != Mode::Export)
			setMode(Mode::Export);
		ImGui::SameLine();
		if (ImGui::RadioButton(T("Receive / Import"), mode == Mode::Import) && mode != Mode::Import)
			setMode(Mode::Import);
#if defined(HAVE_SAVE_TRANSFER_LAN) || defined(HOLLYCAST_HAVE_SAVE_INTERNET)
		auto chooseMethod = [](const char *label, Method choice) {
			if (ImGui::RadioButton(label, method == choice) && method != choice)
			{
				method = choice;
				message.clear();
			}
		};
		chooseMethod(T("File"), Method::File);
#ifdef HAVE_SAVE_TRANSFER_LAN
		ImGui::SameLine();
		chooseMethod(T("Local network"), Method::Local);
#endif
#ifdef HOLLYCAST_HAVE_SAVE_INTERNET
		ImGui::SameLine();
		chooseMethod(T("Internet"), Method::Internet);
#endif
#endif
		ImGui::Separator();
		if (mode == Mode::Export && incompleteScan)
			ImGui::TextWrapped("%s", T("Some saves or folders could not be read. Check folder permissions before relying on this backup."));
		if (mode == Mode::Import && method == Method::File)
		{
			ImGui::TextWrapped("%s", T("Open a .hollysave file to review its contents before importing."));
			if (ImGui::Button(T("Open save bundle")))
				pickFile();
		}
		else if (mode == Mode::Export && rows.empty() && !busy && message.empty())
			ImGui::TextWrapped("%s", T("No VMUs or save states found. Check your save folders in Settings."));
	}
	ImGui::EndDisabled();
#ifdef HOLLYCAST_HAVE_SAVE_INTERNET
	if (mode == Mode::Import && method == Method::Internet && !reviewing && !sharing)
	{
		ImGui::BeginDisabled(busy);
		ImGui::TextWrapped("%s", T("Enter the 8-digit code from the sender's Internet screen. You can review the saves before importing."));
		codeInput(T("8-digit code"), internetCode);
		if (ImGui::Button(T("Connect to sender")))
		{
			const auto code = internet::normalizeCode(internetCode);
			if (code.empty())
				message = T("Enter all 8 digits from the sender. Old Internet links won't work with this version.");
			else
			{
				message.clear();
				rows.clear();
				bundlePath.clear();
				stagedInput.reset();
				transferCancelled = false;
				operation = Operation::InternetDownload;
				internetProgress = std::make_unique<internet::Progress>();
				pending = std::async(std::launch::async, downloadSaves, code, gamePaths());
				internetCode.clear();
			}
		}
		ImGui::EndDisabled();
	}
#endif
#ifdef HAVE_SAVE_TRANSFER_LAN
	if (mode == Mode::Import && method == Method::Local && !reviewing)
	{
		ImGui::BeginDisabled(busy);
		if (!receiving)
			ImGui::TextWrapped("%s", T("Connect both devices to the same trusted network. Get a code here and enter it on the sending device."));
		drawReceive();
		ImGui::EndDisabled();
	}
#endif
	ImGui::BeginDisabled(busy || receiving || sharing);
	if (!rows.empty() && !sharing)
	{
		if (ImGui::Button(T("Select all")))
		{
			std::unordered_set<std::string> selectedNames;
			for (auto& row : rows)
			{
				row.selected = !row.incompatible;
				if (row.duplicateName)
				{
					auto key = row.entry.name;
					string_tolower(key);
					row.selected = selectedNames.insert(key).second;
					message = T("Some saves share a filename. Select one copy per name and export the others separately.");
				}
			}
		}
		ImGui::SameLine();
		if (ImGui::Button(T("Clear selection")))
			for (auto& row : rows)
				row.selected = false;
		const auto selectedCount = std::count_if(rows.begin(), rows.end(), [](const Row& row) { return row.selected; });
		ImGui::Text(T("%zu of %zu selected"), static_cast<size_t>(selectedCount), rows.size());
		const auto extraRows = std::count_if(rows.begin(), rows.end(), [](const Row& row) { return row.conflict; });
		const float height = std::min(ImGui::GetIO().DisplaySize.y * .38f,
				(rows.size() + extraRows * 3 + 1) * ImGui::GetTextLineHeightWithSpacing());
		if (ImGui::BeginChild("##SaveTransferEntries", ImVec2(0, height), true))
		{
			scrollWindowFromTouch();
			for (size_t i = 0; i < rows.size(); ++i)
			{
				auto& row = rows[i];
				ImGui::PushID(int(i));
				ImGui::BeginDisabled(row.incompatible);
				if (ImGui::Checkbox("##save", &row.selected) && row.selected && row.duplicateName)
				{
					for (auto& other : rows)
						if (&other != &row && other.selected && other.duplicateName
								&& stricmp(other.entry.name.c_str(), row.entry.name.c_str()) == 0)
						{
							other.selected = false;
							message = T("Only one copy of each filename fits in a bundle. The other copy was deselected.");
						}
				}
				ImGui::EndDisabled();
				ImGui::SameLine();
				ImGui::BeginGroup();
				ImGui::TextWrapped("%s", row.entry.name.c_str());
				if (row.duplicateName)
					ImGui::TextWrapped("%s", row.entry.path.c_str());
				else if (mode == Mode::Export && ImGui::IsItemHovered())
					ImGui::SetTooltip("%s", row.entry.path.c_str());
				if (row.incompatible)
					ImGui::TextDisabled("%s", T("Incompatible save state version"));
				else if (row.keepBoth())
				{
					if (row.newVmuName)
					{
						ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * .6f);
						ImGui::InputText(T("New VMU filename"), &*row.newVmuName);
					}
					else
						ImGui::TextDisabled("%s", T("Import into an unused save slot"));
					if (ImGui::Button(T("Use original destination")))
					{
						row.newVmuName.reset();
						row.useFreeStateSlot = false;
						row.selected = false;
					}
				}
				else if (row.conflict)
				{
					ImGui::TextWrapped("%s", isVmuName(row.entry.name)
							? T("The current card will get a dated copy in the VMU manager.")
							: T("The current state will replace this slot's previous backup."));
					if (ImGui::Button(isVmuName(row.entry.name) ? T("Import under another name") : T("Use a free slot")))
					{
						if (isVmuName(row.entry.name))
						{
							const auto dot = row.entry.name.find_last_of('.');
							row.newVmuName = row.entry.name.substr(0, dot) + "-imported" + row.entry.name.substr(dot);
						}
						else
							row.useFreeStateSlot = true;
						row.selected = true;
					}
				}
				ImGui::EndGroup();
				ImGui::PopID();
			}
		}
		ImGui::EndChild();
		if (mode == Mode::Export)
		{
			if (selectedCount == 0)
				ImGui::TextWrapped("%s", T("Select one or more VMUs or save states above."));
			if (method == Method::File)
			{
				ImGui::BeginDisabled(!selectedCount);
				if (ImGui::Button(T("Export to folder")))
					pickFile();
				ImGui::EndDisabled();
			}
#ifdef HAVE_SAVE_TRANSFER_LAN
			if (method == Method::Local)
			{
				ImGui::TextWrapped("%s", T("On the other device, choose Receive, Local network, then Get local code."));
				codeInput(T("Local receiver code"), receiverCode);
				ImGui::BeginDisabled(!selectedCount);
				if (ImGui::Button(T("Send to Hollycast")))
				{
					message.clear();
					transferCancelled = false;
					operation = Operation::Send;
					pending = std::async(std::launch::async, sendSaves, trim_ws(receiverCode, " \r\n\t"), selectedRows());
				}
				ImGui::EndDisabled();
			}
#endif
#ifdef HOLLYCAST_HAVE_SAVE_INTERNET
			if (method == Method::Internet)
			{
				ImGui::TextWrapped("%s", T("Share the code privately. Keep Hollycast open on both devices while the encrypted saves pass through Cloudflare."));
				ImGui::BeginDisabled(!selectedCount);
				if (ImGui::Button(T("Create Internet code")))
				{
					message.clear();
					operation = Operation::InternetShare;
					transferCancelled = false;
					internetProgress = std::make_unique<internet::Progress>();
					pending = std::async(std::launch::async, [](const std::vector<Row>& selected) {
						auto staged = stageSelection(selected);
						auto input = openRead(staged->temporaryPath());
						internet::send(*input, *internetProgress, transferCancelled);
						return Result{};
					}, selectedRows());
				}
				ImGui::EndDisabled();
			}
#endif
		}
		else
		{
			if (std::any_of(rows.begin(), rows.end(), [](const Row& row) { return isStateName(row.entry.name); }))
				ImGui::TextWrapped("%s", T("Load states with the original game and a compatible build. Loading a state can restore its VMU contents."));
			const auto replacements = std::count_if(rows.begin(), rows.end(), [](const Row& row) { return row.replaces(); });
			ImGui::BeginDisabled(!selectedCount || game_started);
			if (ImGui::Button(replacements ? T("Review replacements") : T("Import selected")))
			{
				if (replacements)
					ImGui::OpenPopup(T("Review replacements"));
				else
					startImport();
			}
			ImGui::EndDisabled();
			ImGui::SetNextWindowSize(ImVec2(std::min(uiScaled(540.f), ImGui::GetIO().DisplaySize.x * .9f), 0));
			if (ImGui::BeginPopupModal(T("Review replacements"), nullptr, ImGuiWindowFlags_AlwaysAutoResize))
			{
				ImGui::TextWrapped("%s", T("Use the incoming saves in their original slots?"));
				if (std::any_of(rows.begin(), rows.end(), [](const Row& row) { return row.replaces() && isVmuName(row.entry.name); }))
					ImGui::TextWrapped("%s", T("Current VMUs will appear in the VMU manager with the date and time."));
				if (std::any_of(rows.begin(), rows.end(), [](const Row& row) { return row.replaces() && isStateName(row.entry.name); }))
					ImGui::TextWrapped("%s", T("Each current state becomes the slot's backup. The older backup will be replaced."));
				if (ImGui::BeginChild("##Replacements", ImVec2(0, std::min(ImGui::GetIO().DisplaySize.y * .3f,
						(replacements + 1) * ImGui::GetTextLineHeightWithSpacing()))))
				{
					scrollWindowFromTouch();
					for (const auto& row : rows)
						if (row.replaces())
							ImGui::TextWrapped("%s", row.entry.name.c_str());
				}
				ImGui::EndChild();
				if (ImGui::Button(T("Go back")))
					ImGui::CloseCurrentPopup();
				ImGui::SameLine();
				if (ImGui::Button(T("Back up and replace")))
				{
					ImGui::CloseCurrentPopup();
					startImport();
				}
				ImGui::EndPopup();
			}
		}
	}
	if (pending.valid() && !sharing)
		ImGui::TextUnformatted(operation == Operation::Send ? T("Sending…")
				: operation == Operation::Import ? T("Importing saves…") : T("Preparing saves…"));
	if (!sharing && !message.empty())
		ImGui::TextWrapped("%s", message.c_str());
	ImGui::EndDisabled();
#ifdef HOLLYCAST_HAVE_SAVE_INTERNET
	if (internetProgress)
		drawInternetProgress();
#endif
	if (pending.valid() && (operation == Operation::InternetDownload || operation == Operation::InternetShare || operation == Operation::Send)
			&& ImGui::Button(T("Cancel transfer")))
		transferCancelled = true;
	ImGui::BeginDisabled(pending.valid() || pickerPending);
	bool close = ImGui::Button(T("Close"));
	if (close && reviewing)
	{
		close = false;
		closeAfterDiscard = true;
		ImGui::OpenPopup(T("Discard incoming saves?"));
	}
	ImGui::SetNextWindowSize(ImVec2(std::min(uiScaled(440.f), ImGui::GetIO().DisplaySize.x * .9f), 0));
	if (ImGui::BeginPopupModal(T("Discard incoming saves?"), nullptr, ImGuiWindowFlags_AlwaysAutoResize))
	{
		ImGui::TextWrapped("%s", stagedInput && method != Method::File
				? T("The remaining saves will need to be sent again. Saves already imported will stay on this device.")
				: T("This ends the review. Your original file and any saves already imported will stay on this device."));
		if (ImGui::Button(T("Keep reviewing")))
			ImGui::CloseCurrentPopup();
		ImGui::SameLine();
		if (ImGui::Button(T("Discard")))
		{
			close = closeAfterDiscard;
			setMode(Mode::Import);
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}
	if (close)
	{
#ifdef HOLLYCAST_HAVE_SAVE_INTERNET
		internetCode.clear();
#endif
#ifdef HAVE_SAVE_TRANSFER_LAN
		stopReceiving();
#endif
		stagedInput.reset();
		ImGui::CloseCurrentPopup();
	}
	ImGui::EndDisabled();
	if (useFilePicker && pickerPending)
	{
		const bool importing = mode == Mode::Import;
		select_file_popup(picker, onPicked, importing, importing ? "hollysave" : "");
		if (!ImGui::IsPopupOpen(picker))
		{
			std::lock_guard<std::mutex> lock(pickerMutex);
			if (!pickedPath)
				pickedPath = std::string();
		}
	}
	ImGui::EndPopup();
}
}
