// Portions Copyright 2026 The Hollycast Authors
#include "gtest/gtest.h"
#include "ui/setup_checklist_popup.h"
#include "ui/ios_ui_touch_edges.h"


class SetupChecklistPopupTest : public ::testing::Test
{
protected:
	void SetUp() override
	{
		previous = ImGui::GetCurrentContext();
		ImGui::CreateContext();
		auto& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = ImVec2(800, 600);
		io.DeltaTime = 1.0f / 60.0f;
		unsigned char* pixels;
		int width, height;
		io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
	}
	void TearDown() override
	{
		ImGui::DestroyContext();
		ImGui::SetCurrentContext(previous);
	}
	ImGuiContext* previous = nullptr;
};

TEST_F(SetupChecklistPopupTest, ExistingDialogIsPreservedUntilItCloses)
{
	SetupChecklistLifecycle lifecycle;
	lifecycle.libraryReady(true);
	ImGui::NewFrame();
	ImGui::Begin("Library");
	ImGui::OpenPopup("Warning");
	EXPECT_FALSE(openSetupChecklistIfUnblocked(lifecycle, "Checklist"));
	EXPECT_TRUE(ImGui::IsPopupOpen("Warning"));
	EXPECT_FALSE(ImGui::IsPopupOpen("Checklist"));
	ASSERT_TRUE(ImGui::BeginPopupModal("Warning"));
	ImGui::EndPopup();
	ImGui::End();
	ImGui::EndFrame();

	// The request survives into the next frame while the warning is open.
	ImGui::NewFrame();
	ImGui::Begin("Library");
	EXPECT_FALSE(openSetupChecklistIfUnblocked(lifecycle, "Checklist"));
	ASSERT_TRUE(ImGui::BeginPopupModal("Warning"));
	ImGui::CloseCurrentPopup();
	ImGui::EndPopup();
	EXPECT_TRUE(openSetupChecklistIfUnblocked(lifecycle, "Checklist"));
	EXPECT_TRUE(ImGui::IsPopupOpen("Checklist"));
	ImGui::End();
	ImGui::EndFrame();
}

TEST_F(SetupChecklistPopupTest, ManualRequestWaitsForErrorDialog)
{
	SetupChecklistLifecycle lifecycle;
	ImGui::NewFrame();
	ImGui::Begin("Library");
	ImGui::OpenPopup("Error");
	lifecycle.requestManual();
	EXPECT_FALSE(openSetupChecklistIfUnblocked(lifecycle, "Checklist"));
	ASSERT_TRUE(ImGui::BeginPopupModal("Error"));
	ImGui::CloseCurrentPopup();
	ImGui::EndPopup();
	EXPECT_TRUE(openSetupChecklistIfUnblocked(lifecycle, "Checklist"));
	EXPECT_TRUE(ImGui::IsPopupOpen("Checklist"));
	ImGui::End();
	ImGui::EndFrame();
}

TEST_F(SetupChecklistPopupTest, LaterWarningTemporarilyReplacesAndThenRestoresChecklist)
{
	SetupChecklistLifecycle lifecycle;
	lifecycle.libraryReady(true);
	ImGui::NewFrame();
	ImGui::Begin("Library");
	ASSERT_TRUE(openSetupChecklistIfUnblocked(lifecycle, "Checklist"));
	ASSERT_TRUE(ImGui::BeginPopupModal("Checklist"));
	ImGui::EndPopup();
	ImGui::End();
	ImGui::EndFrame();

	ImGui::NewFrame();
	ImGui::Begin("Library");
	ImGui::OpenPopup("Warning");
	EXPECT_FALSE(openSetupChecklistIfUnblocked(lifecycle, "Checklist"));
	ASSERT_TRUE(ImGui::BeginPopupModal("Warning"));
	ImGui::CloseCurrentPopup();
	ImGui::EndPopup();
	EXPECT_TRUE(openSetupChecklistIfUnblocked(lifecycle, "Checklist"));
	EXPECT_TRUE(ImGui::IsPopupOpen("Checklist"));
	ImGui::End();
	ImGui::EndFrame();
}

TEST_F(SetupChecklistPopupTest, LaunchClosesAlreadyOpenAutomaticPopupOnReturn)
{
	SetupChecklistLifecycle lifecycle;
	lifecycle.libraryReady(true);
	ImGui::NewFrame();
	ImGui::Begin("Library");
	ASSERT_TRUE(openSetupChecklistIfUnblocked(lifecycle, "Checklist"));
	ASSERT_TRUE(ImGui::BeginPopupModal("Checklist"));
	ImGui::EndPopup();
	ImGui::End();
	ImGui::EndFrame();

	lifecycle.gameLaunchStarted(true, [](bool) {});
	ImGui::NewFrame();
	ImGui::Begin("Library");
	EXPECT_FALSE(openSetupChecklistIfUnblocked(lifecycle, "Checklist"));
	ASSERT_TRUE(ImGui::BeginPopupModal("Checklist"));
	ASSERT_TRUE(lifecycle.takeAutomaticCloseRequest());
	ImGui::CloseCurrentPopup();
	ImGui::EndPopup();
	EXPECT_FALSE(ImGui::IsPopupOpen("Checklist"));
	ImGui::End();
	ImGui::EndFrame();
}

TEST_F(SetupChecklistPopupTest, QuickTouchActivatesDoneWhenBothEdgesPrecedeTheFrame)
{
	IosUiTouchEdges touchEdges;
	SetupChecklistLifecycle lifecycle;
	lifecycle.libraryReady(true);
	ImVec2 doneCenter;
	int saves = 0;
	auto frame = [&](bool submitEdges, bool pointerPressed = false, bool pointerInDisplay = true) {
		ImGuiIO& io = ImGui::GetIO();
		if (submitEdges)
			touchEdges.submit(io, io.DisplaySize);
		// Simulate the end-of-frame UIKit pointer snapshot seen by gui_newFrame.
		io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
		io.AddMousePosEvent(pointerInDisplay ? doneCenter.x : -FLT_MAX,
			pointerInDisplay ? doneCenter.y : -FLT_MAX);
		io.AddMouseButtonEvent(ImGuiMouseButton_Left, pointerPressed);
		ImGui::NewFrame();
		ImGui::Begin("Library");
		openSetupChecklistIfUnblocked(lifecycle, "Checklist");
		ImGui::SetNextWindowPos(ImVec2(80, 80));
		ImGui::SetNextWindowSize(ImVec2(360, 280));
		if (ImGui::BeginPopupModal("Checklist"))
		{
			if (ImGui::Button("Done", ImVec2(200, 40)))
			{
				lifecycle.dismissed([&](bool pending) {
					EXPECT_FALSE(pending);
					++saves;
				});
				ImGui::CloseCurrentPopup();
			}
			const ImVec2 min = ImGui::GetItemRectMin();
			const ImVec2 max = ImGui::GetItemRectMax();
			doneCenter = ImVec2((min.x + max.x) / 2, (min.y + max.y) / 2);
			ImGui::EndPopup();
		}
		const bool checklistOpen = ImGui::IsPopupOpen("Checklist");
		ImGui::End();
		ImGui::EndFrame();
		return checklistOpen;
	};
	for (int i = 0; i < 3; ++i)
		ASSERT_TRUE(frame(false));

	// Without the adapter, the only event submitted is the final released
	// snapshot. A short tap whose edges fell between frames cannot activate.
	ASSERT_TRUE(frame(false));
	EXPECT_EQ(saves, 0);

	touchEdges.setActive(false);
	touchEdges.record(doneCenter, true);
	touchEdges.record(doneCenter, false);
	touchEdges.setActive(true);
	ASSERT_TRUE(frame(true));
	EXPECT_EQ(saves, 0);

	// UIKit cancels the held gesture outside the display when focus is lost.
	touchEdges.record(doneCenter, true);
	ASSERT_TRUE(frame(true, true));
	touchEdges.record(ImVec2(-1, -1), false);
	for (int i = 0; i < 6; ++i)
		ASSERT_TRUE(frame(true, false, false));
	EXPECT_EQ(saves, 0);

	// Both UIKit edges arrive during the same frame interval, including a
	// small change in position between the beginning and end of the touch.
	touchEdges.record(doneCenter, true);
	touchEdges.record(ImVec2(doneCenter.x + 2, doneCenter.y + 1), false);
	for (int i = 0; i < 6; ++i)
		frame(true);
	EXPECT_FALSE(frame(true));
	EXPECT_EQ(saves, 1);

	lifecycle.requestManual();
	for (int i = 0; i < 3; ++i)
		ASSERT_TRUE(frame(true));
	touchEdges.record(doneCenter, true);
	touchEdges.record(doneCenter, false);
	for (int i = 0; i < 6; ++i)
		frame(true);
	EXPECT_FALSE(frame(true));
	EXPECT_EQ(saves, 2);
}
