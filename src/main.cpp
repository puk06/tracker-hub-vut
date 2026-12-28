#include "backend_client.h"
#include "log.h"
#include "vut_source.h"

#include "ultimate_tracker.h"

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>
#include <unistd.h>

using tracker_hub_vut::backend_client;
using tracker_hub_vut::vut_source;

namespace
{
// Keep in sync with tracker-hub-core's BackendSupervisor.
constexpr int exit_dongle_unavailable = 3;

volatile std::sig_atomic_t stop_requested = 0;

void signal_handler(int)
{
	stop_requested = 1;
}

std::string resolve_socket()
{
	if (const char * env = std::getenv("TRACKER_HUB_BACKEND_SOCKET"); env and *env)
		return env;

	if (const char * runtime = std::getenv("XDG_RUNTIME_DIR"); runtime and *runtime)
		return (std::filesystem::path(runtime) / "tracker-hub" / "backend.sock").string();

	return (std::filesystem::path(std::filesystem::temp_directory_path()) /
	        ("tracker-hub-" + std::to_string(getuid())) /
	        "backend.sock")
	        .string();
}

void usage(const char * program)
{
	std::fprintf(stderr,
	             "Usage: %s [OPTIONS]\n"
	             "\n"
	             "Options:\n"
	             "  --hub-socket PATH   Tracker Hub backend socket\n"
	             "  --source-id ID      Source ID (default: vut:default)\n"
	             "  -h, --help          Show this help\n"
	             "\n"
	             "The backend socket defaults to\n"
	             "  $TRACKER_HUB_BACKEND_SOCKET\n"
	             "  $XDG_RUNTIME_DIR/tracker-hub/backend.sock\n"
	             "  /tmp/tracker-hub-<uid>/backend.sock\n",
	             program);
}
} // namespace

int main(int argc, char ** argv)
{
	std::string socket_path;
	std::string source_id = "vut:default";

	for (int i = 1; i < argc; ++i)
	{
		const std::string argument = argv[i];
		if (argument == "--hub-socket" and i + 1 < argc)
			socket_path = argv[++i];
		else if (argument == "--source-id" and i + 1 < argc)
			source_id = argv[++i];
		else if (argument == "-h" or argument == "--help")
		{
			usage(argv[0]);
			return 0;
		}
		else
		{
			LOG_ERROR("unknown argument: %s", argument.c_str());
			usage(argv[0]);
			return 2;
		}
	}

	if (socket_path.empty())
		socket_path = resolve_socket();

	LOG_INFO("VIVE Ultimate Tracker SDK %s (%u tracker slots)", vive::GetVersion(), vive::GetNumTrackers());
	LOG_INFO("backend socket: %s", socket_path.c_str());

	vut_source source(source_id);
	backend_client client(socket_path, source_id, source);
	source.set_client(client);

	std::signal(SIGINT, signal_handler);
	std::signal(SIGTERM, signal_handler);

	client.start();

	if (not vive::StartTrackerServer())
	{
		LOG_ERROR("failed to start the VIVE Ultimate Tracker server");
		LOG_ERROR("close VIVE Hub and check that the tracker dongle is connected");
		LOG_ERROR("waiting for manual re-detection");
		client.stop();
		return exit_dongle_unavailable;
	}

	// StartTrackerServer() can return before the SDK worker has opened the
	// dongle. Wait for the ServerStart callback so a failed asynchronous
	// open causes this process to exit and be restarted by the supervisor.
	const auto startup_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (not source.server_started() and
	       not stop_requested and
	       not source.stop_requested() and
	       not client.shutdown_requested() and
	       std::chrono::steady_clock::now() < startup_deadline)
		std::this_thread::sleep_for(std::chrono::milliseconds(100));

	if (not source.server_started() and not stop_requested and not client.shutdown_requested())
	{
		LOG_ERROR("VUT SDK server did not start; the tracker dongle may be disconnected");
		LOG_ERROR("waiting for manual re-detection");
		client.stop();
		return exit_dongle_unavailable;
	}

	while (not stop_requested and not source.stop_requested() and not client.shutdown_requested())
		std::this_thread::sleep_for(std::chrono::milliseconds(100));

	if (source.stop_requested() and not stop_requested and not client.shutdown_requested())
	{
		LOG_WARN("VUT SDK server stopped unexpectedly; waiting for manual re-detection");
		vive::StopTrackerServer();
		client.stop();
		return exit_dongle_unavailable;
	}

	LOG_INFO("stopping VUT backend");
	vive::StopTrackerServer();
	client.stop();

	return 0;
}
