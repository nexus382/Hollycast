// Portions Copyright 2026 The Hollycast Authors
#ifdef HOLLYCAST_HAVE_WEBRTC
#include "gtest/gtest.h"
#include "ui/remoteplay/webrtc_peer.h"
#include "ui/remoteplay/h264_encoder.h"
#include "ui/remoteplay/audio_stream.h"
#include "audio/audiostream.h"
#include "cfg/option.h"
#include "json.hpp"
#include <rtc/rtc.hpp>
#include <rtc/rtp.hpp>
#include <atomic>
#include <chrono>
#include <cstring>
#include <future>
#include <mutex>
#include <queue>
#include <thread>
#include <cmath>

TEST(RemotePlayTest, WebRtcDeliversVideoAudioAndDirectInput)
{
	using Json = nlohmann::json;
	using namespace std::chrono_literals;
	struct State {
		std::mutex mutex;
		std::queue<std::pair<bool, Json>> signaling;
		std::atomic<int> packets { 0 };
		std::atomic<uint32_t> videoTimestamp { 0 };
		std::atomic<int> audioPackets { 0 };
		std::atomic<bool> inputReceived { false };
		std::atomic<bool> pongReceived { false };
		std::vector<std::shared_ptr<rtc::Track>> tracks;
		std::shared_ptr<rtc::DataChannel> input;
		void push(bool toHost, Json message) {
			std::lock_guard<std::mutex> lock(mutex);
			signaling.emplace(toHost, std::move(message));
		}
	};
	auto state = std::make_shared<State>();
	auto receiver = std::make_shared<rtc::PeerConnection>();
	auto secondState = std::make_shared<State>();
	auto secondReceiver = std::make_shared<rtc::PeerConnection>();
	auto configureReceiver = [](const std::shared_ptr<rtc::PeerConnection>& peer, const std::shared_ptr<State>& media)
	{
		peer->onLocalDescription([media](rtc::Description description) {
			media->push(true, {{"kind", "answer"}, {"sdp", std::string(description)}});
		});
		peer->onLocalCandidate([media](rtc::Candidate candidate) {
			media->push(true, {{"kind", "candidate"}, {"candidate", std::string(candidate)}, {"mid", candidate.mid()}});
		});
		peer->onTrack([media](std::shared_ptr<rtc::Track> track) {
			{
				std::lock_guard<std::mutex> lock(media->mutex);
				media->tracks.push_back(track);
			}
			track->onMessage([weak = std::weak_ptr<State>(media), audio = track->mid() == "audio"](rtc::message_variant message) {
				auto media = weak.lock();
				auto bytes = std::get_if<rtc::binary>(&message);
				rtc::RtpHeader header;
				if (!media || !bytes || bytes->size() < sizeof(header))
					return;
				std::memcpy(&header, bytes->data(), sizeof(header));
				if (audio && header.payloadType() == 111)
					media->audioPackets++;
				else if (!audio && header.payloadType() == 96 && header.marker())
				{
					media->videoTimestamp = header.timestamp();
					media->packets++;
				}
			});
		});
	};
	configureReceiver(receiver, state);
	configureReceiver(secondReceiver, secondState);
	receiver->onDataChannel([state](std::shared_ptr<rtc::DataChannel> channel) {
		state->input = channel;
		channel->onOpen([weak = std::weak_ptr<rtc::DataChannel>(channel)] {
			if (auto channel = weak.lock()) {
				channel->send(std::string("{\"t\":\"btn\",\"k\":\"A\",\"p\":1}"));
				channel->send(std::string("{\"t\":\"ping\"}"));
			}
		});
		channel->onMessage([weak = std::weak_ptr<State>(state)](rtc::message_variant message) {
			if (auto state = weak.lock())
				if (auto text = std::get_if<std::string>(&message))
					state->pongReceived = Json::parse(*text).value("t", "") == "pong";
		});
	});
	struct Cleanup {
		std::shared_ptr<rtc::PeerConnection> receiver;
		std::shared_ptr<rtc::PeerConnection> secondReceiver;
		std::string turnUrl;
		~Cleanup()
		{
			remoteplay::stopAudioStreaming();
			remoteplay::rtcSessionStop(2);
			remoteplay::rtcSessionStop(3);
			receiver->close();
			secondReceiver->close();
			config::RemotePlayTurnUrl = turnUrl;
		}
	} cleanup { receiver, secondReceiver, config::RemotePlayTurnUrl.get() };

	config::RemotePlayTurnUrl = "";
	remoteplay::rtcSessionStart(3, [state](const std::string& message) {
		state->push(false, Json::parse(message));
	}, [state](const std::string& message) {
		state->inputReceived = Json::parse(message).value("t", "") == "btn";
	});
	remoteplay::startAudioStreaming();
	std::atomic<uint32_t> timestamp { 0 };
	auto encoder = remoteplay::H264Encoder::create(64, 64, 30, 200,
		[&timestamp](const std::vector<u8>& sample, bool keyframe) {
			remoteplay::rtcPushSample(sample, keyframe, timestamp.fetch_add(3000));
		});
	ASSERT_NE(encoder, nullptr);
	std::vector<u8> pixels(64 * 64 * 3, 128);
	u64 sample = 0;
	auto pumpSignaling = [](int player, const std::shared_ptr<State>& peerState, const std::shared_ptr<rtc::PeerConnection>& peer)
	{
		std::queue<std::pair<bool, Json>> pending;
		{
			std::lock_guard<std::mutex> lock(peerState->mutex);
			pending.swap(peerState->signaling);
		}
		while (!pending.empty())
		{
			auto [toHost, message] = std::move(pending.front());
			pending.pop();
			if (toHost)
				remoteplay::rtcSessionHandleMessage(player, message.dump());
			else if (message["kind"] == "offer")
				peer->setRemoteDescription(rtc::Description(message["sdp"].get<std::string>(), "offer"));
			else if (message["kind"] == "candidate")
				peer->addRemoteCandidate(rtc::Candidate(message["candidate"].get<std::string>(), message["mid"].get<std::string>()));
		}
	};
	auto pump = [&]
	{
		pumpSignaling(3, state, receiver);
		pumpSignaling(2, secondState, secondReceiver);
		if (remoteplay::rtcSessionConnected(3))
		{
			encoder->encodeRgb(pixels.data(), 64, 64);
			for (u32 i = 0; i < SAMPLE_COUNT; i++, sample++)
				WriteSample((s16)(std::sin(sample * 880.0 * 6.2831853 / 44100) * 12000),
					(s16)(std::sin(sample * 440.0 * 6.2831853 / 44100) * 12000));
		}
	};
	auto waitFor = [&](auto ready)
	{
		const auto deadline = std::chrono::steady_clock::now() + 8s;
		while (!ready() && std::chrono::steady_clock::now() < deadline)
		{
			pump();
			std::this_thread::sleep_for(10ms);
		}
		return ready();
	};
	waitFor([&] { return state->packets > 0 && state->audioPackets > 0 && state->inputReceived && state->pongReceived; });
	ASSERT_TRUE(remoteplay::rtcSessionConnected(3));
	ASSERT_GT(state->packets.load(), 0) << "Connected peers must deliver encoded RTP video";
	EXPECT_GT(state->audioPackets.load(), 0) << "AICA samples must reach the receiver as Opus RTP audio";
	EXPECT_TRUE(state->inputReceived) << "Controller events must reach the host over WebRTC";
	EXPECT_TRUE(state->pongReceived) << "Input latency probes must use the same direct channel";

	// Compare RTP timestamps so packets already in flight cannot satisfy a later phase.
	auto firstPeerReceivesNewFrame = [&](uint32_t firstTimestamp)
	{
		return remoteplay::rtcSessionConnected(3) && state->videoTimestamp >= firstTimestamp;
	};
	uint32_t firstTimestamp = timestamp.load();
	// A host accepts a new guest on a different thread from its video sender.
	auto secondJoin = std::async(std::launch::async, [secondState] {
		remoteplay::rtcSessionStart(2, [secondState](const std::string& message) {
			secondState->push(false, Json::parse(message));
		});
	});
	ASSERT_TRUE(waitFor([&] { return remoteplay::rtcSessionConnected(2) && firstPeerReceivesNewFrame(firstTimestamp); }))
		<< "The first guest must receive new video as the second guest connects";
	secondJoin.get();

	firstTimestamp = timestamp.load();
	ASSERT_TRUE(waitFor([&] {
		return firstPeerReceivesNewFrame(firstTimestamp)
			&& remoteplay::rtcSessionConnected(2) && secondState->videoTimestamp >= firstTimestamp;
	})) << "Both guests must receive new video after the second guest connects";

	remoteplay::rtcSessionStop(2);
	firstTimestamp = timestamp.load();
	EXPECT_TRUE(waitFor([&] { return firstPeerReceivesNewFrame(firstTimestamp); }))
		<< "Stopping the second slot must preserve the first guest's video";

	// This protocol is rejected by libdatachannel before the second peer can signal.
	config::RemotePlayTurnUrl = "https://127.0.0.1";
	remoteplay::rtcSessionStart(2, {});
	EXPECT_FALSE(remoteplay::rtcSessionConnected(2));
	firstTimestamp = timestamp.load();
	EXPECT_TRUE(waitFor([&] { return firstPeerReceivesNewFrame(firstTimestamp); }))
		<< "Failed peer initialization must preserve the first guest's video";

	remoteplay::rtcSessionStop(3);
	EXPECT_FALSE(remoteplay::rtcAnySession()) << "The failed second slot must leave no session behind";
}
#endif
