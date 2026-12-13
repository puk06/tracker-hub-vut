#pragma once

#include "tracker_hub_protocol.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <nlohmann/json.hpp>
#include <span>
#include <string>
#include <thread>

namespace tracker_hub_vut
{

// Backend-side client for the Tracker Hub backend protocol.
class backend_client
{
public:
	struct listener
	{
		virtual ~listener() = default;

		virtual void backend_connected() {}
		virtual void backend_disconnected() {}
		virtual void backend_control(const nlohmann::json &) {}
	};

	backend_client(std::string socket_path, std::string source_id, listener & listener);
	~backend_client();

	backend_client(const backend_client &) = delete;
	backend_client & operator=(const backend_client &) = delete;

	void start();
	void stop();

	bool connected() const
	{
		return connected_.load();
	}

	bool shutdown_requested() const
	{
		return shutdown_.load();
	}

	bool send_tracker_added(const nlohmann::json & value);
	bool send_tracker_pose(uint32_t backend_tracker_id, const tracker_hub::tracker_pose & value);
	bool send_tracker_state(const nlohmann::json & value);
	bool send_tracker_removed(const nlohmann::json & value);

private:
	enum class read_result
	{
		frame,
		timeout,
		disconnected,
	};

	enum class io_result
	{
		ok,
		timeout,
		disconnected,
	};

	void run(std::stop_token stop);
	bool connect_socket();
	void disconnect_socket();
	bool send_hello();
	bool send_frame(tracker_hub::message_type type, std::span<const uint8_t> payload);
	bool send_json(tracker_hub::message_type type, const nlohmann::json & value);
	read_result read_frame(tracker_hub::frame & out, int timeout_ms);
	io_result recv_exact(void * data, size_t size, int timeout_ms);
	void handle_frame(const tracker_hub::frame & value);

	std::string socket_path;
	std::string source_id;
	listener & listener_;

	std::jthread thread;
	std::mutex send_mutex;
	std::atomic<int> fd{-1};
	std::atomic<bool> connected_{false};
	std::atomic<bool> shutdown_{false};
	uint64_t sequence = 0; // guarded by send_mutex
};

} // namespace tracker_hub_vut
