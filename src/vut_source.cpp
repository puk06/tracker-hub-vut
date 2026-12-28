#include "vut_source.h"

#include "log.h"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <format>
#include <iterator>
#include <string>

namespace tracker_hub_vut
{

namespace
{
constexpr int64_t ten_seconds_ns = 10'000'000'000LL;

int64_t monotonic_ns()
{
	timespec ts{};
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return int64_t(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
}

const char * state_name(uint8_t state)
{
	static constexpr const char * names[] = {
	        "unpaired",
	        "pairing",
	        "paired",
	        "connecting",
	        "connected",
	        "initialized",
	        "syncing",
	        "build_map",
	        "ready",
	};

	return state < std::size(names) ? names[state] : "unknown";
}

bool is_connected_state(uint8_t state)
{
	return state >= vive::Connected;
}

struct quat
{
	float x;
	float y;
	float z;
	float w;
};

quat multiply(const quat & a, const quat & b)
{
	return {
	        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
	        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
	        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
	        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
	};
}

quat conjugate(const quat & value)
{
	return {-value.x, -value.y, -value.z, value.w};
}

quat normalize(const quat & value)
{
	const float norm = std::sqrt(value.x * value.x + value.y * value.y + value.z * value.z + value.w * value.w);
	if (not std::isfinite(norm) or norm < 1e-6f)
		return {0.0f, 0.0f, 0.0f, 1.0f};

	return {value.x / norm, value.y / norm, value.z / norm, value.w / norm};
}

// Maps the SDK Isaac Sim axes (+X forward, +Y left, +Z up) to OpenXR
// (+X right, +Y up, -Z forward).
constexpr quat basis{-0.5f, 0.5f, 0.5f, 0.5f};

} // namespace

vut_source::vut_source(std::string source_id) :
        source_id(std::move(source_id)),
        trackers(vive::GetNumTrackers())
{
}

void vut_source::set_client(backend_client & value)
{
	client = &value;
}

void vut_source::ServerStart()
{
	server_started_ = true;
	LOG_INFO("VUT tracker server started");
}

void vut_source::ServerStop()
{
	server_started_ = false;
	LOG_INFO("VUT tracker server stopped");
	stop_requested_ = true;
}

void vut_source::Add(uint32_t tracker_id, char const * name)
{
	if (tracker_id >= trackers.size())
	{
		LOG_WARN("SDK added tracker with invalid id %u", tracker_id);
		return;
	}

	const std::string serial = (name and *name) ? name : std::format("id-{}", tracker_id);

	{
		std::lock_guard lock(mutex);
		auto & tracker = trackers[tracker_id];
		tracker.serial = serial;
		tracker.name = std::format("VIVE Ultimate Tracker {}", serial);
		tracker.added = true;
		tracker.connected = true;
		tracker.last_state = 0xFF;
		tracker.last_battery = 0xFF;
	}

	LOG_INFO("tracker %u added: %s", tracker_id, serial.c_str());
	send_added(tracker_id);
}

void vut_source::Update(const vive::TrackerData & data)
{
	if (data.Id >= trackers.size())
		return;

	if (not clock_offset_ready.load() or
	    std::chrono::steady_clock::now() - last_clock_refresh > std::chrono::seconds(10))
		refresh_clock_offset();

	bool added_now = false;
	bool state_changed = false;

	{
		std::lock_guard lock(mutex);
		auto & tracker = trackers[data.Id];

		if (not tracker.added)
		{
			tracker.serial = std::format("id-{}", data.Id);
			tracker.name = std::format("VIVE Ultimate Tracker {}", tracker.serial);
			tracker.added = true;
			tracker.connected = true;
			added_now = true;
		}

		const bool connected = is_connected_state(data.State);
		if (connected != tracker.connected or data.State != tracker.last_state or data.Battery != tracker.last_battery)
		{
			tracker.connected = connected;
			tracker.last_state = data.State;
			tracker.last_battery = data.Battery;
			state_changed = true;
		}

		tracker.last_flags = static_cast<uint8_t>(data.Flags);
	}

	if (added_now)
		send_added(data.Id);
	if (state_changed)
		send_state(data.Id);

	send_pose(data);
}

void vut_source::Click(uint32_t tracker_id, int button_id, int clicks)
{
	LOG_INFO("tracker %u button %d clicks %d", tracker_id, button_id, clicks);
}

void vut_source::Remove(uint32_t tracker_id)
{
	if (tracker_id >= trackers.size())
		return;

	{
		std::lock_guard lock(mutex);
		auto & tracker = trackers[tracker_id];
		tracker.connected = false;
		tracker.added = false;
		tracker.last_state = 0xFF;
	}

	const nlohmann::json value = {
	        {"source", source_id},
	        {"backend_tracker_id", tracker_id},
	};

	if (client)
		client->send_tracker_removed(value);

	LOG_INFO("tracker %u removed", tracker_id);
}

void vut_source::CommandResponse(const vive::TrackerCommandResponse & response)
{
	LOG_INFO("SDK command '%s' -> '%s'",
	         response.Command ? response.Command : "",
	         response.Result ? response.Result : "");

	if (not response.TrackerStates)
		return;

	const uint32_t count = std::min<uint32_t>(response.NumTrackers, trackers.size());
	for (uint32_t i = 0; i < count; ++i)
	{
		const uint8_t state = static_cast<uint8_t>(response.TrackerStates[i]);
		bool changed = false;

		{
			std::lock_guard lock(mutex);
			auto & tracker = trackers[i];
			if (not tracker.added)
				continue;

			const bool connected = is_connected_state(state);
			if (state != tracker.last_state or connected != tracker.connected)
			{
				tracker.last_state = state;
				tracker.connected = connected;
				changed = true;
			}
		}

		if (changed)
			send_state(i);
	}
}

void vut_source::backend_connected()
{
	LOG_INFO("Tracker Hub connected; resending tracker metadata");

	std::vector<uint32_t> added;
	{
		std::lock_guard lock(mutex);
		for (uint32_t i = 0; i < trackers.size(); ++i)
		{
			if (trackers[i].added)
				added.push_back(i);
		}
	}

	for (uint32_t tracker_id: added)
	{
		send_added(tracker_id);
		send_state(tracker_id);
	}
}

void vut_source::backend_disconnected()
{
	LOG_WARN("Tracker Hub disconnected; keeping the SDK server running");
}

void vut_source::backend_control(const nlohmann::json & control)
{
	const auto source = control.value("source", std::string{});
	if (source != source_id)
		return;

	const int tracker_id = control.value("backend_tracker_id", -1);
	if (tracker_id < 0 or tracker_id >= static_cast<int>(trackers.size()))
		return;

	if (control.contains("enabled"))
		LOG_INFO("tracker %d logical enabled=%s", tracker_id, control["enabled"].get<bool>() ? "true" : "false");

	if (control.contains("power"))
	{
		const auto power = control["power"].get<std::string>();
		if (power == "off")
			send_command(tracker_id, std::format("PowerOff {}", tracker_id));
		else
			LOG_WARN("power '%s' is not supported by the VUT SDK", power.c_str());
	}

	if (control.value("pair", false))
		send_command(tracker_id, std::format("Pairing {}", tracker_id));

	if (control.contains("identify"))
		send_command(tracker_id, std::format("Echo {}", tracker_id));
}

void vut_source::refresh_clock_offset()
{
	const int64_t sdk_us = vive::GetTimestamp();
	if (sdk_us <= 0)
		return;

	clock_offset_ns = monotonic_ns() - sdk_us * 1'000;
	clock_offset_ready = true;
	last_clock_refresh = std::chrono::steady_clock::now();
}

int64_t vut_source::to_monotonic_ns(int64_t timestamp_us)
{
	const int64_t now = monotonic_ns();

	if (not clock_offset_ready.load())
		refresh_clock_offset();

	if (timestamp_us < 0 or timestamp_us > 9'000'000'000'000'000LL)
		return now;

	const int64_t result = timestamp_us * 1'000 + clock_offset_ns.load();
	if (result < now - ten_seconds_ns or result > now + 1'000'000'000LL)
		return now;

	return result;
}

void vut_source::send_added(uint32_t tracker_id)
{
	tracker copy;
	{
		std::lock_guard lock(mutex);
		if (tracker_id >= trackers.size() or not trackers[tracker_id].added)
			return;
		copy = trackers[tracker_id];
	}

	if (not client)
		return;

	const nlohmann::json value = {
	        {"source", source_id},
	        {"backend_tracker_id", tracker_id},
	        {"serial", copy.serial},
	        {"name", copy.name},
	        {"model", "VIVE Ultimate Tracker"},
	        {"battery", nullptr},
	        {"capabilities", {"battery", "power", "pair", "identify"}},
	};

	client->send_tracker_added(value);
}

void vut_source::send_state(uint32_t tracker_id)
{
	tracker copy;
	{
		std::lock_guard lock(mutex);
		if (tracker_id >= trackers.size() or not trackers[tracker_id].added)
			return;
		copy = trackers[tracker_id];
	}

	if (not client)
		return;

	const nlohmann::json value = {
	        {"source", source_id},
	        {"backend_tracker_id", tracker_id},
	        {"connected", copy.connected},
	        {"battery", copy.last_battery == 0xFF ? nlohmann::json(nullptr) : nlohmann::json(copy.last_battery)},
	        {"state", state_name(copy.last_state)},
	};

	client->send_tracker_state(value);
}

void vut_source::send_pose(const vive::TrackerData & data)
{
	if (not client)
		return;

	const quat sdk_orientation = normalize({
	        data.Rotation[0],
	        data.Rotation[1],
	        data.Rotation[2],
	        data.Rotation[3],
	});

	const quat openxr_orientation = normalize(multiply(multiply(basis, sdk_orientation), conjugate(basis)));

	const bool rotation_only = data.Flags & vive::TrackerFlag_RotationOnly;

	uint32_t flags = tracker_hub::orientation_valid;
	if (not rotation_only)
	{
		flags |= tracker_hub::position_valid;
		flags |= tracker_hub::linear_velocity_valid;
		flags |= tracker_hub::angular_velocity_valid;
	}

	if (data.State == vive::Ready)
	{
		flags |= tracker_hub::orientation_tracked;
		if (not rotation_only)
			flags |= tracker_hub::position_tracked;
	}

	tracker_hub::tracker_pose pose;
	pose.time_ns = to_monotonic_ns(data.Timestamp_us);
	pose.p.position = {-data.Location[1], data.Location[2], -data.Location[0]};
	pose.p.orientation = {openxr_orientation.x, openxr_orientation.y, openxr_orientation.z, openxr_orientation.w};
	pose.p.relation_flags = flags;
	pose.linear_velocity = {-data.Velocity[1], data.Velocity[2], -data.Velocity[0]};
	pose.angular_velocity = {-data.AngularVelocity[1], data.AngularVelocity[2], -data.AngularVelocity[0]};
	pose.battery = data.Battery;
	pose.connected = true;
	pose.enabled = true;

	client->send_tracker_pose(data.Id, pose);
}

void vut_source::send_command(uint32_t tracker_id, const std::string & command)
{
	LOG_INFO("sending SDK command for tracker %u: %s", tracker_id, command.c_str());
	if (not SendCommand(command.c_str()))
		LOG_WARN("SDK rejected command: %s", command.c_str());
}

} // namespace tracker_hub_vut
