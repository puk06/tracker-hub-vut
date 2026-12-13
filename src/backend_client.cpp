#include "backend_client.h"

#include "log.h"

#include <cerrno>
#include <chrono>
#include <cstring>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace tracker_hub_vut
{

namespace
{
void retry_delay(std::stop_token stop)
{
	for (int i = 0; i < 10 && not stop.stop_requested(); ++i)
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
}
} // namespace

backend_client::backend_client(std::string socket_path, std::string source_id, listener & listener) :
        socket_path(std::move(socket_path)),
        source_id(std::move(source_id)),
        listener_(listener)
{
}

backend_client::~backend_client()
{
	stop();
}

void backend_client::start()
{
	if (thread.joinable())
		return;
	thread = std::jthread([this](std::stop_token stop) { run(stop); });
}

void backend_client::stop()
{
	thread.request_stop();
	disconnect_socket();
	if (thread.joinable())
		thread.join();
}

bool backend_client::send_tracker_added(const nlohmann::json & value)
{
	return send_json(tracker_hub::message_type::tracker_added, value);
}

bool backend_client::send_tracker_pose(uint32_t backend_tracker_id, const tracker_hub::tracker_pose & value)
{
	return send_frame(
	        tracker_hub::message_type::backend_tracker_pose,
	        tracker_hub::encode_backend_tracker_pose(backend_tracker_id, value));
}

bool backend_client::send_tracker_state(const nlohmann::json & value)
{
	return send_json(tracker_hub::message_type::backend_tracker_state, value);
}

bool backend_client::send_tracker_removed(const nlohmann::json & value)
{
	return send_json(tracker_hub::message_type::backend_tracker_removed, value);
}

void backend_client::run(std::stop_token stop)
{
	while (not stop.stop_requested() and not shutdown_.load())
	{
		if (not connect_socket())
		{
			retry_delay(stop);
			continue;
		}

		if (not send_hello())
		{
			disconnect_socket();
			retry_delay(stop);
			continue;
		}

		connected_ = true;
		listener_.backend_connected();

		while (not stop.stop_requested() and not shutdown_.load())
		{
			tracker_hub::frame value;
			const auto result = read_frame(value, 100);

			if (result == read_result::timeout)
				continue;
			if (result == read_result::disconnected)
				break;

			try
			{
				handle_frame(value);
			}
			catch (const std::exception & e)
			{
				LOG_WARN("could not handle message: %s", e.what());
			}
		}

		connected_ = false;
		listener_.backend_disconnected();
		disconnect_socket();

		if (not shutdown_.load())
			retry_delay(stop);
	}
}

bool backend_client::connect_socket()
{
	if (socket_path.empty() or socket_path.size() >= sizeof(sockaddr_un::sun_path))
	{
		LOG_WARN("invalid Tracker Hub socket path '%s'", socket_path.c_str());
		return false;
	}

	int new_fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (new_fd < 0)
		return false;

	sockaddr_un address{};
	address.sun_family = AF_UNIX;
	std::memcpy(address.sun_path, socket_path.c_str(), socket_path.size() + 1);

	if (::connect(new_fd, reinterpret_cast<sockaddr *>(&address), sizeof(address)) < 0)
	{
		::close(new_fd);
		return false;
	}

	{
		std::lock_guard lock(send_mutex);
		fd = new_fd;
	}
	return true;
}

void backend_client::disconnect_socket()
{
	std::lock_guard lock(send_mutex);
	const int current = fd.exchange(-1);
	if (current >= 0)
		::close(current);
	connected_ = false;
}

bool backend_client::send_hello()
{
	const nlohmann::json source = {
	        {"id", source_id},
	        {"kind", "vut"},
	        {"display_name", "VIVE Ultimate Tracker"},
	        {"space_fingerprint", nullptr},
	        {"capabilities", {"battery", "power", "pair", "identify"}},
	};

	const nlohmann::json hello = {
	        {"protocol", {{"min", tracker_hub::protocol_version}, {"max", tracker_hub::protocol_version}}},
	        {"backend", "tracker-hub-vut"},
	        {"backend_version", "0.1.0"},
	        {"sources", nlohmann::json::array({source})},
	};

	if (not send_json(tracker_hub::message_type::backend_hello, hello))
		return false;

	LOG_INFO("connected to Tracker Hub at %s", socket_path.c_str());
	return true;
}

bool backend_client::send_frame(tracker_hub::message_type type, std::span<const uint8_t> payload)
{
	std::lock_guard lock(send_mutex);
	const int current = fd.load();
	if (current < 0)
		return false;

	const tracker_hub::frame value{
	        .version_major = tracker_hub::version_major,
	        .version_minor = tracker_hub::version_minor,
	        .type = type,
	        .sequence = sequence++,
	        .payload = std::vector<uint8_t>(payload.begin(), payload.end()),
	};

	const auto bytes = tracker_hub::encode_frame(value);
	size_t sent = 0;
	while (sent < bytes.size())
	{
		const ssize_t result = ::send(current, bytes.data() + sent, bytes.size() - sent, MSG_NOSIGNAL);
		if (result < 0)
		{
			if (errno == EINTR)
				continue;
			fd = -1;
			connected_ = false;
			::close(current);
			return false;
		}
		if (result == 0)
			return false;
		sent += result;
	}

	return true;
}

bool backend_client::send_json(tracker_hub::message_type type, const nlohmann::json & value)
{
	return send_frame(type, tracker_hub::cbor_encode(value));
}

backend_client::io_result backend_client::recv_exact(void * data, size_t size, int timeout_ms)
{
	auto * out = static_cast<uint8_t *>(data);
	size_t done = 0;
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);

	while (done < size)
	{
		const int current = fd.load();
		if (current < 0)
			return io_result::disconnected;

		const auto now = std::chrono::steady_clock::now();
		if (now >= deadline)
			return done == 0 ? io_result::timeout : io_result::disconnected;

		pollfd descriptor{
		        .fd = current,
		        .events = POLLIN,
		        .revents = 0,
		};

		const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
		int result;
		do
		{
			result = ::poll(&descriptor, 1, static_cast<int>(remaining));
		} while (result < 0 and errno == EINTR);

		if (result == 0)
			return done == 0 ? io_result::timeout : io_result::disconnected;
		if (result < 0)
			return io_result::disconnected;
		if (descriptor.revents & (POLLERR | POLLNVAL))
			return io_result::disconnected;
		if ((descriptor.revents & POLLHUP) and not(descriptor.revents & POLLIN))
			return io_result::disconnected;
		if (not(descriptor.revents & (POLLIN | POLLHUP)))
			continue;

		const ssize_t received = ::recv(current, out + done, size - done, 0);
		if (received == 0)
			return io_result::disconnected;
		if (received < 0)
		{
			if (errno == EINTR or errno == EAGAIN or errno == EWOULDBLOCK)
				continue;
			return io_result::disconnected;
		}

		done += received;
	}

	return io_result::ok;
}

backend_client::read_result backend_client::read_frame(tracker_hub::frame & out, int timeout_ms)
{
	std::array<uint8_t, tracker_hub::header_size> header{};
	const auto header_result = recv_exact(header.data(), header.size(), timeout_ms);
	if (header_result == io_result::timeout)
		return read_result::timeout;
	if (header_result == io_result::disconnected)
		return read_result::disconnected;

	const uint32_t length = uint32_t(header[8]) |
	                        (uint32_t(header[9]) << 8) |
	                        (uint32_t(header[10]) << 16) |
	                        (uint32_t(header[11]) << 24);

	if (length > tracker_hub::max_payload)
		return read_result::disconnected;

	std::vector<uint8_t> bytes(header.begin(), header.end());
	bytes.resize(tracker_hub::header_size + length);
	if (length > 0)
	{
		const auto payload_result = recv_exact(bytes.data() + tracker_hub::header_size, length, timeout_ms);
		if (payload_result != io_result::ok)
			return read_result::disconnected;
	}

	try
	{
		out = tracker_hub::decode_frame(bytes);
	}
	catch (const std::exception & e)
	{
		LOG_WARN("invalid frame: %s", e.what());
		return read_result::disconnected;
	}

	return read_result::frame;
}

void backend_client::handle_frame(const tracker_hub::frame & value)
{
	switch (value.type)
	{
		case tracker_hub::message_type::backend_welcome: {
			const auto welcome = tracker_hub::cbor_decode(value.payload);
			LOG_INFO("Tracker Hub session %s, protocol %u",
			         welcome.value("session_id", "").c_str(),
			         welcome.value("protocol", 0));
			break;
		}

		case tracker_hub::message_type::backend_control:
			listener_.backend_control(tracker_hub::cbor_decode(value.payload));
			break;

		case tracker_hub::message_type::backend_shutdown:
			LOG_INFO("Tracker Hub requested shutdown");
			shutdown_ = true;
			break;

		case tracker_hub::message_type::backend_error: {
			const auto error = tracker_hub::cbor_decode(value.payload);
			LOG_WARN("Tracker Hub error %s: %s",
			         error.value("code", "error").c_str(),
			         error.value("message", "").c_str());
			if (error.value("fatal", false))
				shutdown_ = true;
			break;
		}

		case tracker_hub::message_type::ping:
			send_frame(tracker_hub::message_type::pong, {});
			break;

		default:
			break;
	}
}

} // namespace tracker_hub_vut
