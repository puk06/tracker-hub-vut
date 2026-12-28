#pragma once

#include "backend_client.h"

#include "ultimate_tracker.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace tracker_hub_vut
{

// Translates VIVE Ultimate Tracker SDK callbacks into Tracker Hub backend
// messages.
class vut_source : public vive::ITrackerSubscriber, public backend_client::listener
{
public:
	explicit vut_source(std::string source_id);
	~vut_source() override = default;

	void set_client(backend_client & client);

	bool stop_requested() const
	{
		return stop_requested_.load();
	}

	bool server_started() const
	{
		return server_started_.load();
	}

	// vive::ITrackerSubscriber
	void ServerStart() override;
	void ServerStop() override;
	void Add(uint32_t tracker_id, char const * name) override;
	void Update(const vive::TrackerData & data) override;
	void Click(uint32_t tracker_id, int button_id, int clicks) override;
	void Remove(uint32_t tracker_id) override;
	void CommandResponse(const vive::TrackerCommandResponse & response) override;

	// backend_client::listener
	void backend_connected() override;
	void backend_disconnected() override;
	void backend_control(const nlohmann::json & control) override;

private:
	struct tracker
	{
		std::string serial;
		std::string name;
		bool added = false;
		bool connected = false;
		uint8_t last_state = 0xFF;
		uint8_t last_battery = 0xFF;
		uint8_t last_flags = 0xFF;
	};

	void refresh_clock_offset();
	int64_t to_monotonic_ns(int64_t timestamp_us);
	void send_added(uint32_t tracker_id);
	void send_state(uint32_t tracker_id);
	void send_pose(const vive::TrackerData & data);
	void send_command(uint32_t tracker_id, const std::string & command);

	backend_client * client = nullptr;
	std::string source_id;
	std::vector<tracker> trackers;
	std::mutex mutex;
	std::atomic<bool> stop_requested_{false};
	std::atomic<bool> server_started_{false};
	std::atomic<int64_t> clock_offset_ns{0};
	std::atomic<bool> clock_offset_ready{false};
	std::chrono::steady_clock::time_point last_clock_refresh{};
};

} // namespace tracker_hub_vut
