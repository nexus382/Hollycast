// Portions Copyright 2026 The Hollycast Authors
#include "gtest/gtest.h"
#include "ui/graphics_motion.h"
#include "ui/graphics_capture.h"
#include "ui/graphics_compare_view.h"
#include "ui/graphics_profile.h"
#include "ui/graphics_controls.h"
#include "cfg/final_scaling.h"
#include "json.hpp"

namespace
{
using graphics_compare::Profile;

TEST(GraphicsCaptureTest, ReplayConvertsOnlyTheCopyWhenColorLayoutsDiffer)
{
	rend_context scene {};
	scene.Clear();
	// Four background vertices and one predecoded two-volume vertex.
	scene.verts.resize(5);
	for (auto& v : scene.verts)
	{
		v.x = 17.f;
		v.u = 0.25f;
		for (auto color : { v.col, v.spc, v.col1, v.spc1 })
		{
			color[0] = 11;
			color[1] = 22;
			color[2] = 33;
			color[3] = 44;
		}
	}

	for (auto source : { RenderType::Vulkan, RenderType::DirectX11 })
	{
		graphics_compare::CapturedRenderState saved;
		saved.capture(scene, source);
		rend_context replay {};
		for (auto target : { RenderType::DirectX9, RenderType::OpenGL, RenderType::DirectX11_OIT,
				RenderType::Metal, source })
		{
			saved.restore(replay, target);
			ASSERT_EQ(scene.verts.size(), replay.verts.size());
			const bool swap = isDirectX(source) != isDirectX(target);
			for (auto& v : replay.verts)
			{
				EXPECT_EQ(17.f, v.x);
				EXPECT_EQ(0.25f, v.u);
				for (auto color : { v.col, v.spc, v.col1, v.spc1 })
				{
					EXPECT_EQ(swap ? 33 : 11, color[0]);
					EXPECT_EQ(22, color[1]);
					EXPECT_EQ(swap ? 11 : 33, color[2]);
					EXPECT_EQ(44, color[3]);
				}
			}
			replay.verts.front().col[0] = 0;
		}
	}
}

TEST(GraphicsCaptureTest, CropsDisplayShadersInReadbackCoordinates)
{
	using graphics_compare::captureRect;
	const auto pillarbox = captureRect({ 1920, 1080, 240, 0, 1440, 1080 }, 960, 540);
	EXPECT_EQ(glm::ivec2(120, 0), pillarbox.origin);
	EXPECT_EQ(glm::ivec2(720, 540), pillarbox.size);

	// Rounding both endpoints preserves the center of an odd-sized readback.
	const auto letterbox = captureRect({ 8, 12, 0, 2, 8, 8 }, 8, 9);
	EXPECT_EQ(glm::ivec2(0, 2), letterbox.origin);
	EXPECT_EQ(glm::ivec2(8, 6), letterbox.size);

	const auto plain = captureRect({}, 640, 480);
	EXPECT_EQ(glm::ivec2(0), plain.origin);
	EXPECT_EQ(glm::ivec2(640, 480), plain.size);
}

class GraphicsProfileTest : public ::testing::Test
{
protected:
	void SetUp() override
	{
		original.capture();
		adaptive = config::AdaptiveResolution.get();
		adaptiveMinPercent = config::AdaptiveMinPercent.get();
	}
	void TearDown() override
	{
		original.apply();
		config::AdaptiveResolution.set(adaptive);
		config::AdaptiveMinPercent.set(adaptiveMinPercent);
		config::PostProcessShaderDirectory.set(directory);
		config::AudioVolume.set(volume);
	}

	Profile original;
	bool adaptive = false;
	int adaptiveMinPercent = 67;
	const std::string directory = config::PostProcessShaderDirectory.get();
	const int volume = config::AudioVolume.get();
};

TEST_F(GraphicsProfileTest, EmptyBankAndNonGraphicsChangesAreIgnored)
{
	Profile empty;
	EXPECT_FALSE(empty.matchesCurrent());
	empty.apply();
	EXPECT_TRUE(original.matchesCurrent());
	config::PostProcessShaderDirectory.set("private-directory");
	config::AudioVolume.set((volume + 1) % 101);
	EXPECT_TRUE(original.matchesCurrent());
	original.apply();
	EXPECT_EQ("private-directory", config::PostProcessShaderDirectory.get());
	EXPECT_EQ((volume + 1) % 101, config::AudioVolume.get());
}

#ifdef HOLLYCAST_HAVE_FG
TEST_F(GraphicsProfileTest, FrameGenerationPresetsStayIndependentOfScalingProfiles)
{
	using framegen::Preset;
	const bool enabled = config::FrameGeneration.get();
	const bool lowPower = config::FrameGenLowPower.get();
	const int quality = config::FrameGenQuality.get();

	framegen::setPreset(Preset::Off);
	EXPECT_EQ(Preset::Off, framegen::preset());
	EXPECT_FALSE(framegen::enabled());
	framegen::setPreset(Preset::Performance);
	EXPECT_TRUE(framegen::enabled());
	EXPECT_TRUE(framegen::performance());
	EXPECT_EQ(Preset::Performance, framegen::preset());
	EXPECT_EQ(std::string::npos, Profile::serializeCurrent("Game").find("rend.FrameGenQuality"));
	original.apply();
	EXPECT_EQ(Preset::Performance, framegen::preset());

	config::FrameGenQuality.set(1); // Former Balanced setting.
	EXPECT_EQ(Preset::Quality, framegen::preset());
	config::FrameGenLowPower.set(true);
	EXPECT_EQ(Preset::Performance, framegen::preset());
	framegen::setPreset(Preset::Quality);
	EXPECT_EQ(Preset::Quality, framegen::preset());
	EXPECT_FALSE(framegen::performance());
	EXPECT_FALSE(config::FrameGenLowPower.get());

	config::FrameGeneration.set(enabled);
	config::FrameGenQuality.set(quality);
	config::FrameGenLowPower.set(lowPower);
}

TEST_F(GraphicsProfileTest, DiagnosticsOnlyAffectTheGeneratedSideOfLiveComparison)
{
	using framegen::DebugView;
	const bool enabled = config::FrameGeneration.get();
	const int preview = framegen::preview();
	const auto debug = framegen::previewDebug.load();
	config::FrameGeneration.set(false);
	framegen::previewDebug = DebugView::Coverage;
	framegen::previewSide = 0;
	EXPECT_FALSE(framegen::enabled());
	EXPECT_EQ(DebugView::Normal, framegen::debugView());
	framegen::previewSide = 1;
	EXPECT_TRUE(framegen::enabled());
	EXPECT_EQ(DebugView::Coverage, framegen::debugView());
	framegen::previewSide = -1;
	EXPECT_FALSE(framegen::enabled());
	EXPECT_EQ(DebugView::Normal, framegen::debugView());

	framegen::previewDebug = debug;
	framegen::previewSide = preview;
	config::FrameGeneration.set(enabled);
}
#endif


TEST_F(GraphicsProfileTest, CapturesIndependentBanksAndRestoresTypedValues)
{
	config::RenderResolution.set(480);
	config::SampleTextureFilter.set(19);
	config::MaxFilteredTextureSize.set(128);
	config::PixelBufferSize.set(int64_t{ 4096 } << 20);
	config::ExtraDepthScale.set(1.25f);
	config::PostProcessShader.set(R"(C:\private\single.slangp)");
	config::PostProcessShaders.set({});
	config::PostProcessShaderTechnique.set("Bloom");
	config::PostProcessShaderParameters.set("BRIGHT=0.25");
	Profile bank;
	bank.capture();
	const Profile a = bank;

	config::RenderResolution.set(1440);
	config::SampleTextureFilter.set(8);
	config::MaxFilteredTextureSize.set(1024);
	config::PixelBufferSize.set(int64_t{ 256 } << 20);
	config::ExtraDepthScale.set(1.f);
	config::PostProcessShader.set({});
	config::PostProcessShaders.set({ "/private/first.slangp", "/private/second.fx" });
	config::PostProcessShaderTechnique.set("stack:1=Glow");
	config::PostProcessShaderParameters.set("BRIGHT=0.5;TINT=1,0,0");
	bank.capture();

	EXPECT_TRUE(bank.matchesCurrent());
	EXPECT_FALSE(a.matchesCurrent());
	EXPECT_TRUE(a.differences(a).empty());
	EXPECT_NE(std::string::npos, a.summary().find("480p"));
	EXPECT_NE(std::string::npos, a.summary().find("single.slangp"));
	EXPECT_EQ(std::string::npos, a.summary().find("private"));
	const auto differences = a.differences(bank);
	ASSERT_FALSE(differences.empty());
	for (const auto& text : differences)
		EXPECT_EQ(std::string::npos, text.find("private"));

	a.apply();
	EXPECT_TRUE(a.matchesCurrent());
	EXPECT_EQ(480, config::RenderResolution.get());
	EXPECT_EQ(19, config::SampleTextureFilter.get());
	EXPECT_EQ(128, config::MaxFilteredTextureSize.get());
	EXPECT_EQ(int64_t{ 4096 } << 20, config::PixelBufferSize.get());
	EXPECT_FLOAT_EQ(1.25f, config::ExtraDepthScale.get());
	EXPECT_EQ(R"(C:\private\single.slangp)", config::PostProcessShader.get());
	EXPECT_TRUE(config::PostProcessShaders.get().empty());
	EXPECT_EQ("Bloom", config::PostProcessShaderTechnique.get());
	EXPECT_EQ("BRIGHT=0.25", config::PostProcessShaderParameters.get());

	bank.apply();
	EXPECT_TRUE(bank.matchesCurrent());
	EXPECT_EQ(1440, config::RenderResolution.get());
	EXPECT_EQ((std::vector<std::string>{ "/private/first.slangp", "/private/second.fx" }),
			config::PostProcessShaders.get());
	EXPECT_EQ("stack:1=Glow", config::PostProcessShaderTechnique.get());
	EXPECT_EQ("BRIGHT=0.5;TINT=1,0,0", config::PostProcessShaderParameters.get());
}

TEST_F(GraphicsProfileTest, PreservesReadOnlyGameOverrides)
{
	if (config::Settings::instance().hasPerGameConfig() || config::Fog.isReadOnly())
		GTEST_SKIP();
	const bool forced = !config::Fog.get();
	config::Fog.override(forced);
	original.apply();
	EXPECT_EQ(forced, config::Fog.get());
	EXPECT_TRUE(config::Fog.isReadOnly());
	EXPECT_FALSE(original.matchesCurrent());
	config::Fog.reset();
}

TEST_F(GraphicsProfileTest, DescribesChangedShaderControlsWithoutDuplicatePaths)
{
	const std::string first = "content://provider/private%2FCRT%20Soft.fx";
	config::PostProcessShaders.set({ first });
	config::PostProcessShader.set(first);
	config::PostProcessShaderParameters.set("UNCHANGED=42;STRENGTH=0.25");
	Profile a;
	a.capture();
	config::PostProcessShaders.set({ "/private/Sharp.fx" });
	config::PostProcessShader.set("/private/Sharp.fx");
	config::PostProcessShaderParameters.set("UNCHANGED=42;STRENGTH=0.75");
	Profile b;
	b.capture();
	const auto changes = a.differences(b);
	ASSERT_EQ(2u, changes.size());
	EXPECT_EQ(std::string::npos, changes[0].find("private"));
	EXPECT_NE(std::string::npos, changes[0].find("Sharp.fx"));
	EXPECT_EQ(std::string::npos, changes[1].find("UNCHANGED"));
	EXPECT_NE(std::string::npos, changes[1].find("STRENGTH=0.25"));
	EXPECT_NE(std::string::npos, changes[1].find("STRENGTH=0.75"));
}

TEST_F(GraphicsProfileTest, SavesTypedGraphicsWithoutTouchingAudioOrAcceptingPartialCorruption)
{
	config::PostProcessShaders.set({ R"(C:\user\contrast.slangp)", "/private/scan=1.fx" });
	config::PostProcessShaderParameters.set("Brightness=0.5;Strength=1");
	config::FinalEdgeAA.set(67);
	config::PixelBufferSize.set(int64_t{ 4096 } << 20);
	config::ExtraDepthScale.set(1.25f);
	Profile before;
	before.capture();
	const std::string saved = Profile::serializeCurrent("sample = test");
	config::AudioVolume.set((volume + 1) % 101);
	config::PostProcessShaders.set({});
	config::PostProcessShaderParameters.set("");
	config::FinalEdgeAA.set(0);
	config::PixelBufferSize.set(int64_t{ 256 } << 20);
	config::ExtraDepthScale.set(1.f);
	Profile after;
	after.capture();
	EXPECT_FALSE(Profile::loadSaved(saved.substr(0, saved.size() / 2)));
	const auto pos = saved.find("\"rend.FinalEdgeAA\":67");
	ASSERT_NE(std::string::npos, pos);
	std::string invalid = saved;
	invalid.replace(invalid.find("67", pos), 2, "false");
	EXPECT_FALSE(Profile::loadSaved(invalid));
	invalid = saved;
	invalid.replace(invalid.find("67", pos), 2, "101");
	EXPECT_FALSE(Profile::loadSaved(invalid));
	EXPECT_TRUE(after.matchesCurrent());
	ASSERT_TRUE(Profile::loadSaved(saved));
	EXPECT_TRUE(before.matchesCurrent());
	EXPECT_EQ((volume + 1) % 101, config::AudioVolume.get());
}

TEST_F(GraphicsProfileTest, ReusesOnlyPostPresentationEdits)
{
	EXPECT_FALSE(original.onlyOutputChanges());
	config::FinalEdgeAA.set((config::FinalEdgeAA.get() + 50) % 101);
	config::FinalAntiRinging.set(!config::FinalAntiRinging.get());
	config::LinearInterpolation.set(!config::LinearInterpolation.get());
	EXPECT_TRUE(original.onlyOutputChanges());
	config::UseMipmaps.set(!config::UseMipmaps.get());
	EXPECT_FALSE(original.onlyOutputChanges());
}

TEST_F(GraphicsProfileTest, AutomaticScalingDistinguishesPixelMultiplesFromFractionalSteps)
{
	using config::fractionalFinalScale;
	EXPECT_FALSE(fractionalFinalScale(0, 480, 1280, 960));
	EXPECT_FALSE(fractionalFinalScale(640, 480, 1280, 960));
	EXPECT_FALSE(fractionalFinalScale(2776, 2082, 2776, 2082));
	EXPECT_TRUE(fractionalFinalScale(1920, 1440, 2779, 2084));
	EXPECT_TRUE(fractionalFinalScale(640, 480, 1280, 961));
	EXPECT_TRUE(fractionalFinalScale(1920, 1440, 1280, 960));
}

TEST_F(GraphicsProfileTest, KeepsThreeIndependentOutputFilterBanks)
{
	Profile banks[3];
	for (int i = 0; i < 3; ++i)
	{
		config::FinalScaling.set(i);
		config::FinalSharpness.set(20 * i);
		config::FinalAntiRinging.set(i != 1);
		config::FinalSharpening.set(i + 1);
		banks[i].capture();
	}
	for (int i : { 1, 2, 0 })
	{
		banks[i].apply();
		EXPECT_EQ(i, config::FinalScaling.get());
		EXPECT_EQ(20 * i, config::FinalSharpness.get());
		EXPECT_EQ(i != 1, config::FinalAntiRinging.get());
		EXPECT_EQ(i + 1, config::FinalSharpening.get());
	}
	EXPECT_EQ(4u, banks[0].differences(banks[1]).size());
}

TEST_F(GraphicsProfileTest, FSRChangesReuseTheSourceAndPreserveRegularFilters)
{
	using namespace graphics_compare::options;
	config::RendererType = RenderType::Vulkan;
	config::FinalScaling.set(2);
	config::FinalSharpness.set(32);
	config::FinalSharpening.set(0);
	config::RenderResolution.set(720);
	config::FSRSharpness.set(0);
	Profile regular;
	regular.capture();
	selectScaling(config::fsrFinalScaling);
	config::FSRSharpness.set(100);
	Profile fsr;
	fsr.capture();
	EXPECT_TRUE(config::fsrSelected());
	EXPECT_TRUE(regular.onlyOutputChanges());
	EXPECT_NE(std::string::npos, fsr.summary().find("AMD FSR 1 100%"));
	const auto changes = regular.differences(fsr);
	ASSERT_EQ(2u, changes.size());
	EXPECT_NE(std::string::npos, changes[0].find("Lanczos -> AMD FSR 1"));
	EXPECT_NE(std::string::npos, changes[1].find("0% -> 100%"));
	config::FSRSharpness.set(35);
	EXPECT_TRUE(fsr.onlyOutputChanges());
	selectResolution(480);
	EXPECT_FALSE(fsr.onlyOutputChanges());
	regular.apply();
	EXPECT_EQ(2, config::FinalScaling.get());
	EXPECT_EQ(0, config::FSRSharpness.get());
	fsr.apply();
	EXPECT_EQ(100, config::FSRSharpness.get());
	EXPECT_EQ(720, config::RenderResolution.get());
	EXPECT_EQ(32, config::FinalSharpness.get());
	EXPECT_EQ(0, config::FinalSharpening.get());
}

TEST_F(GraphicsProfileTest, ValidatesFSRProfilesBeforeApplyingAnySetting)
{
	using Json = nlohmann::json;
	config::FinalScaling.set(config::fsrFinalScaling);
	config::FSRSharpness.set(75);
	const auto saved = Json::parse(Profile::serializeCurrent("Spatial"));
	EXPECT_EQ(4, saved["graphics"]["rend.FinalScaling"]);
	EXPECT_EQ(75, saved["graphics"]["rend.FSRSharpness"]);
	config::FinalScaling.set(0);
	config::FSRSharpness.set(0);
	Profile before;
	before.capture();
	for (const auto& invalid : Json::array({ -1, 101, false, 30.5 }))
	{
		auto bad = saved;
		bad["graphics"]["rend.FSRSharpness"] = invalid;
		EXPECT_FALSE(Profile::loadSaved(bad.dump()));
	}
	auto bad = saved;
	bad["graphics"]["rend.FinalScaling"] = 6;
	EXPECT_FALSE(Profile::loadSaved(bad.dump()));
	bad = saved;
	bad["graphics"]["rend.FinalSharpening"] = 4;
	EXPECT_FALSE(Profile::loadSaved(bad.dump()));
	EXPECT_TRUE(before.matchesCurrent());
	ASSERT_TRUE(Profile::loadSaved(saved.dump()));
	EXPECT_EQ(config::fsrFinalScaling, config::FinalScaling.get());
	EXPECT_EQ(75, config::FSRSharpness.get());
	auto legacy = saved;
	legacy["graphics"].erase("rend.FSRSharpness");
	legacy["graphics"]["rend.FinalScaling"] = config::automaticFinalScaling;
	ASSERT_TRUE(Profile::loadSaved(legacy.dump()));
	EXPECT_EQ(config::automaticFinalScaling, config::FinalScaling.get());
	EXPECT_EQ(75, config::FSRSharpness.get());
}

TEST_F(GraphicsProfileTest, VertexPositionUsesCurrentKeyAndAcceptsLegacyProfiles)
{
	config::ScaleVertexPos.set(false);
	auto saved = nlohmann::json::parse(Profile::serializeCurrent("Position"));
	auto& fields = saved["graphics"];
	ASSERT_EQ(false, fields.at("rend.ScaleVertexPosition").get<bool>());
	EXPECT_FALSE(fields.contains("Native depth interpolation"));

	fields["Native depth interpolation"] = true;
	config::ScaleVertexPos.set(true);
	ASSERT_TRUE(Profile::loadSaved(saved.dump()));
	EXPECT_FALSE(config::ScaleVertexPos.get());

	fields.erase("rend.ScaleVertexPosition");
	ASSERT_TRUE(Profile::loadSaved(saved.dump()));
	EXPECT_TRUE(config::ScaleVertexPos.get());
}

TEST_F(GraphicsProfileTest, FastEdgeDefaultsToSixtyAndPreservesSavedSharpness)
{
	config::FastSharpness.set(25);
	const std::string saved = Profile::serializeCurrent("Fast Edge");
	config::FastSharpness.reset();
	EXPECT_EQ(60, config::FastSharpness.get());
	ASSERT_TRUE(Profile::loadSaved(saved));
	EXPECT_EQ(25, config::FastSharpness.get());

	auto legacy = nlohmann::json::parse(saved);
	legacy["graphics"].erase("rend.FastSharpness");
	config::FastSharpness.set(0);
	ASSERT_TRUE(Profile::loadSaved(legacy.dump()));
	EXPECT_EQ(0, config::FastSharpness.get());
}

TEST_F(GraphicsProfileTest, FastEdgeSharpnessSupportsExtendedRangeAndRejectsInvalidProfiles)
{
	config::FastSharpness.set(config::maxFastSharpness);
	const std::string saved = Profile::serializeCurrent("Fast Edge");
	config::FastSharpness.reset();
	ASSERT_TRUE(Profile::loadSaved(saved));
	EXPECT_EQ(config::maxFastSharpness, config::FastSharpness.get());

	auto invalid = nlohmann::json::parse(saved);
	invalid["graphics"]["rend.FastSharpness"] = config::maxFastSharpness + 1;
	EXPECT_FALSE(Profile::loadSaved(invalid.dump()));
	EXPECT_EQ(config::maxFastSharpness, config::FastSharpness.get());

	invalid["graphics"]["rend.FastSharpness"] = -1;
	EXPECT_FALSE(Profile::loadSaved(invalid.dump()));
	EXPECT_EQ(config::maxFastSharpness, config::FastSharpness.get());

	invalid = nlohmann::json::parse(saved);
	invalid["graphics"]["rend.FSRSharpness"] = 101;
	EXPECT_FALSE(Profile::loadSaved(invalid.dump()));
	EXPECT_EQ(config::maxFastSharpness, config::FastSharpness.get());
}

TEST_F(GraphicsProfileTest, FastEdgeHudSamplingRequiresANewSceneAndSurvivesProfileLoad)
{
	config::RendererType = RenderType::Vulkan;
	config::FastHud.reset();
	ASSERT_TRUE(config::FastHud.get());
	config::FinalScaling.set(config::fastFinalScaling);
	Profile enabled;
	enabled.capture();
	const auto saved = Profile::serializeCurrent("HUD");
	config::FastHud.set(false);
	EXPECT_FALSE(enabled.onlyOutputChanges());
	ASSERT_TRUE(Profile::loadSaved(saved));
	EXPECT_TRUE(config::FastHud.get());
	config::FinalScaling.set(0);
	EXPECT_FALSE(enabled.onlyOutputChanges());
	Profile regular;
	regular.capture();
	config::FinalScaling.set(config::fastFinalScaling);
	EXPECT_FALSE(regular.onlyOutputChanges());
}

TEST_F(GraphicsProfileTest, FastEdgeSmoothingIsAnIndependentOutputAdjustment)
{
	config::RendererType = RenderType::Vulkan;
	config::FinalScaling.set(config::fastFinalScaling);
	config::FastSharpness.set(60);
	config::FinalEdgeAA.set(0);
	Profile fast;
	fast.capture();
	config::FinalEdgeAA.set(70);
	EXPECT_TRUE(fast.onlyOutputChanges());
	EXPECT_FALSE(fast.matchesCurrent());
	EXPECT_EQ(60, config::FastSharpness.get());
	fast.apply();
	EXPECT_EQ(0, config::FinalEdgeAA.get());
}

TEST_F(GraphicsProfileTest, FastEdgeChangesReuseTheSourceAndKeepIndependentTuning)
{
	using namespace graphics_compare::options;
	config::RendererType = RenderType::Vulkan;
	config::FinalScaling.set(2);
	config::RenderResolution.set(720);
	config::FastSharpness.set(0);
	config::FastHud.set(false);
	config::SelectiveSupersampling.set(false);
	config::MixedResolution.set(false);
	Profile regular;
	regular.capture();
	selectScaling(config::fastFinalScaling);
	config::FastSharpness.set(63);
	Profile fast;
	fast.capture();
	EXPECT_TRUE(config::fastSelected());
	EXPECT_TRUE(regular.onlyOutputChanges());
	EXPECT_NE(std::string::npos, fast.summary().find("Fast Edge 63%"));
	const auto changes = regular.differences(fast);
	ASSERT_EQ(2u, changes.size());
	EXPECT_NE(std::string::npos, changes[0].find("Lanczos -> Fast Edge"));
	EXPECT_NE(std::string::npos, changes[1].find("0% -> 63%"));
	config::FastSharpness.set(42);
	EXPECT_TRUE(fast.onlyOutputChanges());
	config::SelectiveSupersampling.set(true);
	config::MixedResolution.set(true);
	EXPECT_FALSE(fast.onlyOutputChanges());
	regular.apply();
	EXPECT_EQ(2, config::FinalScaling.get());
	EXPECT_EQ(0, config::FastSharpness.get());
	EXPECT_FALSE(config::SelectiveSupersampling.get());
	EXPECT_FALSE(config::MixedResolution.get());
	fast.apply();
	EXPECT_EQ(config::fastFinalScaling, config::FinalScaling.get());
	EXPECT_EQ(63, config::FastSharpness.get());
	EXPECT_FALSE(config::SelectiveSupersampling.get());
	EXPECT_FALSE(config::MixedResolution.get());
}

TEST_F(GraphicsProfileTest, SavesSelectiveAndMixedSettingsButLeavesAdaptiveResolutionLive)
{
	using Json = nlohmann::json;
	config::SelectiveSupersampling.set(true);
	config::MixedResolution.set(true);
	config::AdaptiveResolution.set(true);
	config::AdaptiveMinPercent.set(81);
	const Json saved = Json::parse(Profile::serializeCurrent("Spatial"));
	EXPECT_TRUE(saved["graphics"]["rend.SelectiveSupersampling"].get<bool>());
	EXPECT_TRUE(saved["graphics"]["rend.MixedResolution"].get<bool>());
	EXPECT_FALSE(saved["graphics"].contains("rend.AdaptiveResolution"));
	EXPECT_FALSE(saved["graphics"].contains("rend.AdaptiveMinPercent"));
	config::SelectiveSupersampling.set(false);
	config::MixedResolution.set(false);
	config::AdaptiveResolution.set(false);
	config::AdaptiveMinPercent.set(55);
	ASSERT_TRUE(Profile::loadSaved(saved.dump()));
	EXPECT_TRUE(config::SelectiveSupersampling.get());
	EXPECT_TRUE(config::MixedResolution.get());
	EXPECT_FALSE(config::AdaptiveResolution.get());
	EXPECT_EQ(55, config::AdaptiveMinPercent.get());
}


#ifdef USE_VULKAN
TEST_F(GraphicsProfileTest, UpscalingPresetsRenderBelowTheSelectedTarget)
{
	using namespace graphics_compare::options;
	const int width = settings.display.width;
	const int height = settings.display.height;
	config::RendererType.set(RenderType::Vulkan);
	config::FinalScaling.set(0);
	config::UpscalingQuality.set(0);
	config::RenderResolution.set(1080);
	config::IntegerScale.set(false);
	config::EmulateFramebuffer.set(false);
	config::Widescreen.set(false);
	config::SuperWidescreen.set(false);
	config::Rotate90.set(false);
	config::StereoSbs.set(false);
	config::PostProcessShaders.set({});
	config::PostProcessShader.set("");
	settings.display.width = 1920;
	settings.display.height = 1080;

	selectUpscaleMethod(1);
	EXPECT_TRUE(config::fastSelected());
	EXPECT_EQ(0, qualityIndex());
	EXPECT_EQ(960, getInternalRenderHeight());
	EXPECT_EQ(glm::ivec2(1440, 1080), getUpscaleTargetSize());
	Profile quality;
	quality.capture();
	EXPECT_NE(std::string::npos, quality.summary().find("960p -> 1080p"));
	selectQuality(1);
	EXPECT_EQ(840, getInternalRenderHeight());
	selectQuality(2);
	EXPECT_EQ(720, getInternalRenderHeight());

	// Neither a smaller window nor a higher DPI display changes the target.
	for (int h : { 720, 2160 })
	{
		settings.display.width = h * 16 / 9;
		settings.display.height = h;
		EXPECT_EQ(720, getInternalRenderHeight());
		EXPECT_EQ(glm::ivec2(1440, 1080), getUpscaleTargetSize());
	}
	settings.display.width = width;
	settings.display.height = height;

	selectResolution(2160);
	EXPECT_EQ(2, qualityIndex());
	EXPECT_EQ(1440, getInternalRenderHeight());
	EXPECT_EQ(glm::ivec2(2880, 2160), getUpscaleTargetSize());
	config::Widescreen.set(true);
	EXPECT_EQ(glm::ivec2(3840, 2160), getUpscaleTargetSize());
	config::Rotate90.set(true);
	EXPECT_EQ(glm::ivec2(2880, 2160), getUpscaleTargetSize());
	config::Rotate90.set(false);
	selectUpscaleMethod(2);
	EXPECT_TRUE(config::fsrSelected());
	EXPECT_EQ(1440, getInternalRenderHeight());
	selectResolution(240);
	EXPECT_EQ(160, getInternalRenderHeight());
	selectQuality(3);
	EXPECT_EQ(0, config::UpscalingQuality.get());
	EXPECT_EQ(240, getInternalRenderHeight());
	EXPECT_EQ(glm::ivec2(0), getUpscaleTargetSize());
	quality.apply();
	EXPECT_EQ(1080, config::RenderResolution.get());
	EXPECT_EQ(960, getInternalRenderHeight());
}

#ifndef LIBRETRO
TEST_F(GraphicsProfileTest, UpscaleReadoutFollowsTargetAndDistinguishesTheLastFrame)
{
	using namespace graphics_compare::options;
	config::RendererType.set(RenderType::Vulkan);
	config::IntegerScale.set(false);
	config::EmulateFramebuffer.set(false);
	config::Widescreen.set(false);
	config::SuperWidescreen.set(false);
	config::Rotate90.set(false);
	config::StereoSbs.set(false);
	config::PostProcessShaders.set({});
	config::PostProcessShader.set("");
	for (int method : { 1, 2 })
	{
		selectUpscaleMethod(method);
		selectResolution(1080);
		selectQuality(0);
		EXPECT_NE(std::string::npos, upscaleSummary().find("1280x960"));
		EXPECT_NE(std::string::npos, upscaleSummary().find("1440x1080"));
		selectQuality(1);
		EXPECT_NE(std::string::npos, upscaleSummary().find("1120x840"));
		selectQuality(2);
		EXPECT_NE(std::string::npos, upscaleSummary().find("960x720"));
		selectResolution(1440);
		EXPECT_NE(std::string::npos, upscaleSummary().find("1920x1440"));
		EXPECT_EQ(960, getInternalRenderHeight());
		config::Widescreen.set(true);
		selectResolution(2160);
		EXPECT_NE(std::string::npos, upscaleSummary().find("2560x1440"));
		EXPECT_NE(std::string::npos, upscaleSummary().find("3840x2160"));
		config::Widescreen.set(false);
		selectQuality(3);
		EXPECT_EQ(std::string::npos, upscaleSummary().find("3840x2160"));
		EXPECT_EQ(2160, getInternalRenderHeight());
	}

	EXPECT_TRUE(upscaleFrameText({}).empty());
	upscaling::FrameInfo frame { { 960, 720 }, { 1440, 1080 }, { 1024, 768 }, config::fastFinalScaling };
	const auto text = upscaleFrameText(frame);
	EXPECT_NE(std::string::npos, text.find("960x720"));
	EXPECT_NE(std::string::npos, text.find("1440x1080"));
	EXPECT_NE(std::string::npos, text.find("1024x768"));
	frame.target = glm::uvec2(0);
	EXPECT_EQ(std::string::npos, upscaleFrameText(frame).find("1440x1080"));
}
#endif

TEST_F(GraphicsProfileTest, IncompatibleUpscalingModesLeaveTheResolutionIntact)
{
	using namespace graphics_compare::options;
	config::RendererType.set(RenderType::Vulkan);
	config::FinalScaling.set(config::fastFinalScaling);
	config::UpscalingQuality.set(static_cast<int>(config::UpscalePreset::Quality));
	config::RenderResolution.set(1080);
	config::IntegerScale.set(true);
	config::StereoSbs.set(false);
	config::EmulateFramebuffer.set(false);
	config::PostProcessShaders.set({});
	config::PostProcessShader.set("");
	EXPECT_EQ(1080, getInternalRenderHeight());
	config::IntegerScale.set(false);
	config::PostProcessShader.set("display.slangp");
	EXPECT_EQ(1080, getInternalRenderHeight());
	config::PostProcessShader.set("");
	config::EmulateFramebuffer.set(true);
	EXPECT_EQ(1080, getInternalRenderHeight());
	config::EmulateFramebuffer.set(false);
	selectUpscaleMethod(0);
	EXPECT_EQ(1080, getInternalRenderHeight());
	EXPECT_EQ(glm::ivec2(0), getUpscaleTargetSize());
	selectUpscaleMethod(1);
	EXPECT_EQ(960, getInternalRenderHeight());
}

TEST_F(GraphicsProfileTest, UpscalingProfilesValidatePresetsAndKeepLegacySizes)
{
	using Json = nlohmann::json;
	using namespace graphics_compare::options;
	config::RendererType.set(RenderType::Vulkan);
	config::FinalScaling.set(config::fsrFinalScaling);
	config::UpscalingQuality.set(static_cast<int>(config::UpscalePreset::Balanced));
	config::RenderResolution.set(720);
	Profile automatic;
	automatic.capture();
	Json saved = Json::parse(Profile::serializeCurrent("Automatic input"));
	EXPECT_EQ(2, saved["graphics"]["rend.UpscalingQuality"]);
	config::FinalScaling.set(0);
	EXPECT_FALSE(automatic.onlyOutputChanges());
	config::UpscalingQuality.set(0);
	config::RenderResolution.set(480);
	ASSERT_TRUE(Profile::loadSaved(saved.dump()));
	EXPECT_TRUE(automatic.matchesCurrent());
	for (int invalid : { -1, 4 })
	{
		saved["graphics"]["rend.UpscalingQuality"] = invalid;
		saved["graphics"]["rend.Resolution"] = 960;
		EXPECT_FALSE(Profile::loadSaved(saved.dump()));
		EXPECT_TRUE(automatic.matchesCurrent());
	}
	saved["graphics"].erase("rend.UpscalingQuality");
	ASSERT_TRUE(Profile::loadSaved(saved.dump()));
	EXPECT_EQ(0, config::UpscalingQuality.get());
	EXPECT_EQ(960, getInternalRenderHeight());
}
#endif

TEST(GraphicsMotionTest, ThreeWayViewCyclesEachSideAndRestoresPairModes)
{
	using graphics_compare::View;
	View view;
	view.mode = View::Mode::Edges;
	view.selectProfiles(3);
	EXPECT_EQ(3, view.size());
	EXPECT_EQ(View::Mode::Vertical, view.mode);
	EXPECT_EQ('C', view.letter(2));
	view.flip();
	EXPECT_EQ(View::Mode::B, view.mode);
	view.flip();
	EXPECT_EQ(View::Mode::C, view.mode);
	view.flip();
	EXPECT_EQ(View::Mode::A, view.mode);
	view.selectProfiles(2);
	EXPECT_EQ(2, view.size());
	EXPECT_EQ('B', view.letter(0));
	EXPECT_EQ('C', view.letter(1));
	view.mode = View::Mode::Sharpness;
	EXPECT_TRUE(view.showingDifference());
	view.selectProfiles(1);
	EXPECT_EQ('A', view.letter(0));
	EXPECT_EQ('C', view.letter(1));
	EXPECT_TRUE(view.showingDifference());
}

TEST(GraphicsMotionTest, CapsCompletePairsWithoutDownscaling)
{
	using namespace graphics_compare::motion;
	constexpr std::uint64_t mib = 1024 * 1024;
	EXPECT_EQ(128 * mib, cacheBudget(0));
	EXPECT_EQ(32 * mib, cacheBudget(192 * mib));
	EXPECT_EQ(512 * mib, cacheBudget(3072 * mib));
	EXPECT_EQ(1024 * mib, cacheBudget(8192 * mib));

	const auto full = rgbaBytes(3840, 2160);
	const auto small = rgbaBytes(640, 360);
	const auto budget = cacheBudget(3072 * mib);
	EXPECT_EQ(8, frameLimit(60, budget, full, full));
	EXPECT_EQ(30, frameLimit(30, budget, small, small, 2 * full));
	EXPECT_EQ(60, frameLimit(100, budget, small, small, 2 * full));
	const auto exact = 2 * full + 24 * small;
	EXPECT_EQ(12, frameLimit(12, exact, small, small, 2 * full));
	EXPECT_EQ(11, frameLimit(12, exact - 1, small, small, 2 * full));
	EXPECT_EQ(0, frameLimit(12, budget, rgbaBytes(0, 480), small));
	EXPECT_EQ(0, frameLimit(12, budget, small, small, budget + 1));
	EXPECT_EQ(0, frameLimit(12, UINT64_MAX, UINT64_MAX, small));
}

TEST(GraphicsMotionTest, BudgetsThreeCompletePicturesAndThePauseReserve)
{
	using namespace graphics_compare::motion;
	EXPECT_EQ(10, frameLimit(60, 3200, 100, 80, 200, 120));
	EXPECT_EQ(0, frameLimit(60, 499, 100, 80, 200, 120));
	EXPECT_EQ(1, frameLimit(60, 500, 100, 80, 200, 120));
	EXPECT_EQ(0, frameLimit(60, 500, 100, 80, 0, UINT64_MAX));
}

TEST(GraphicsMotionTest, PreservesMultiFieldFramesAndRecoversFromClockResets)
{
	using graphics_compare::motion::interval;
	EXPECT_DOUBLE_EQ(1. / 30, interval(100, 300, 100, 6000));
	EXPECT_DOUBLE_EQ(1. / 50, interval(300, 100, 120, 6000));
	EXPECT_DOUBLE_EQ(1. / 50, interval(100, 100, 120, 6000));
	EXPECT_DOUBLE_EQ(1. / 50, interval(100, 10000, 120, 6000));
	EXPECT_DOUBLE_EQ(1. / 60, interval(0, 0, 0, 0));
}

TEST(GraphicsMotionTest, TracksRecordedCadenceAcrossMissedTicksAndSpeedChanges)
{
	using namespace graphics_compare::motion;
	const std::vector<double> offsets { 0., 0.02, 0.06, 0.08 };
	EXPECT_DOUBLE_EQ(0.1, duration(offsets));
	EXPECT_EQ(-1, frameAt({}, 0, 0., 1.));
	EXPECT_EQ(0, frameAt({ 0. }, 0, 100., 1.));
	EXPECT_EQ(1, frameAt(offsets, 0, 0.059, 1.));
	EXPECT_EQ(2, frameAt(offsets, 0, 0.06, 1.));
	EXPECT_EQ(1, frameAt(offsets, 0, 0.06, 0.5));
	EXPECT_EQ(0, frameAt(offsets, 0, 0.06, 0.25));
	EXPECT_EQ(3, frameAt(offsets, 2, 0.04, 0.5));
	EXPECT_EQ(0, frameAt(offsets, 2, 0.16, 0.25));
	EXPECT_EQ(2, frameAt(offsets, 0, 123.06, 1.));
}
}
