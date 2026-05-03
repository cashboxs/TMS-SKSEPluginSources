#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>

#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <string>
#include <string_view>

#include <ShlObj_core.h>

// This plugin does not access FSMP, HDT-SMP, DynamicHDT internals,
// physics objects, skeletons, bones, XML files, or memory patches.
// It only listens for player animation events and sends SKSE ModEvents.

namespace
{
	constexpr auto PLUGIN_NAME = "TMS_PhysicsSmoother";
	constexpr auto LOG_FILE_NAME = "TMS_PhysicsSmoother.log";

	constexpr auto MOD_EVENT_PRE_ENTER = "TMS_FurnitureSMP_OnPreEnter";
	constexpr auto MOD_EVENT_ENTER = "TMS_FurnitureSMP_OnEnter";
	constexpr auto MOD_EVENT_EXIT = "TMS_FurnitureSMP_OnExit";

	constexpr double PRE_ENTER_COOLDOWN_SECONDS = 2.0;
	constexpr double ENTER_COOLDOWN_SECONDS = 2.0;
	constexpr double EXIT_COOLDOWN_SECONDS = 2.0;

	std::chrono::steady_clock::time_point g_lastPreEnterTime{};
	std::chrono::steady_clock::time_point g_lastEnterTime{};
	std::chrono::steady_clock::time_point g_lastExitTime{};

	bool g_sinkRegistered = false;

	std::string ToLower(std::string_view input)
	{
		std::string out(input);

		std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
			return static_cast<char>(std::tolower(c));
		});

		return out;
	}

	bool CooldownReady(std::chrono::steady_clock::time_point& lastTime, double cooldownSeconds)
	{
		const auto now = std::chrono::steady_clock::now();

		if (lastTime.time_since_epoch().count() == 0) {
			lastTime = now;
			return true;
		}

		const auto elapsed = std::chrono::duration<double>(now - lastTime).count();

		if (elapsed >= cooldownSeconds) {
			lastTime = now;
			return true;
		}

		return false;
	}

	bool IsPreEnterEvent(std::string_view tag)
	{
		return ToLower(tag) == "startanimatedcamera";
	}

	bool IsEnterEvent(std::string_view tag)
	{
		return ToLower(tag) == "idlechairsitting";
	}

	bool IsExitEvent(std::string_view tag)
	{
		const auto lowerTag = ToLower(tag);

		return lowerTag == "idlefurnitureexit" ||
			lowerTag == "idlechairgetup";
	}

	std::filesystem::path GetLogPath()
	{
		PWSTR documentsPath = nullptr;
		std::filesystem::path result;

		if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_DEFAULT, nullptr, &documentsPath))) {
			result = std::filesystem::path(documentsPath) /
				"My Games" /
				"Skyrim Special Edition" /
				"SKSE" /
				LOG_FILE_NAME;

			CoTaskMemFree(documentsPath);
		} else {
			result = LOG_FILE_NAME;
		}

		return result;
	}

	void InitLogger()
	{
		try {
			const auto logPath = GetLogPath();
			std::filesystem::create_directories(logPath.parent_path());

			auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(logPath.string(), true);
			auto logger = std::make_shared<spdlog::logger>(PLUGIN_NAME, sink);

			logger->set_level(spdlog::level::info);
			logger->flush_on(spdlog::level::info);
			logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%l] %v");

			spdlog::set_default_logger(logger);

			spdlog::info("{} logger initialized.", PLUGIN_NAME);
			spdlog::info("Log path: {}", logPath.string());
		} catch (...) {
		}
	}

	void SendFurnitureEvent(const char* eventName, RE::Actor* actor, std::string_view tag)
	{
		if (!actor) {
			return;
		}

		auto* eventSource = SKSE::GetModCallbackEventSource();
		if (!eventSource) {
			spdlog::warn("ModCallbackEventSource is null.");
			return;
		}

		SKSE::ModCallbackEvent modEvent{
			eventName,
			std::string(tag),
			1.0f,
			actor
		};

		eventSource->SendEvent(&modEvent);

		spdlog::info("Furniture event sent. event='{}' actor='{}' tag='{}'",
			eventName,
			actor->GetDisplayFullName(),
			tag);
	}

	class AnimationEventSink final :
		public RE::BSTEventSink<RE::BSAnimationGraphEvent>
	{
	public:
		RE::BSEventNotifyControl ProcessEvent(
			const RE::BSAnimationGraphEvent* event,
			RE::BSTEventSource<RE::BSAnimationGraphEvent>*)
			override
		{
			if (!event) {
				return RE::BSEventNotifyControl::kContinue;
			}

			auto* player = RE::PlayerCharacter::GetSingleton();
			if (!player) {
				return RE::BSEventNotifyControl::kContinue;
			}

			const std::string tag = event->tag.c_str();

			if (IsPreEnterEvent(tag)) {
				if (CooldownReady(g_lastPreEnterTime, PRE_ENTER_COOLDOWN_SECONDS)) {
					SendFurnitureEvent(MOD_EVENT_PRE_ENTER, player, tag);
				}

				return RE::BSEventNotifyControl::kContinue;
			}

			if (IsEnterEvent(tag)) {
				if (CooldownReady(g_lastEnterTime, ENTER_COOLDOWN_SECONDS)) {
					SendFurnitureEvent(MOD_EVENT_ENTER, player, tag);
				}

				return RE::BSEventNotifyControl::kContinue;
			}

			if (IsExitEvent(tag)) {
				if (CooldownReady(g_lastExitTime, EXIT_COOLDOWN_SECONDS)) {
					SendFurnitureEvent(MOD_EVENT_EXIT, player, tag);
				}

				return RE::BSEventNotifyControl::kContinue;
			}

			return RE::BSEventNotifyControl::kContinue;
		}
	};

	AnimationEventSink g_animationEventSink;

	void RegisterPlayerAnimationSink()
	{
		if (g_sinkRegistered) {
			return;
		}

		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!player) {
			return;
		}

		const bool ok = player->AddAnimationGraphEventSink(&g_animationEventSink);

		if (ok) {
			g_sinkRegistered = true;
			spdlog::info("Player animation event sink registered.");
		}
	}

	void MessageHandler(SKSE::MessagingInterface::Message* message)
	{
		if (!message) {
			return;
		}

		switch (message->type) {
		case SKSE::MessagingInterface::kPostLoadGame:
		case SKSE::MessagingInterface::kNewGame:
			g_sinkRegistered = false;
			RegisterPlayerAnimationSink();
			break;

		default:
			break;
		}
	}
}

SKSEPluginLoad(const SKSE::LoadInterface* skse)
{
	SKSE::Init(skse);

	InitLogger();

	spdlog::info("{} loading...", PLUGIN_NAME);

	const auto* plugin = SKSE::PluginDeclaration::GetSingleton();
	if (plugin) {
		spdlog::info("Plugin name: {}", plugin->GetName());
		spdlog::info("Plugin version: {}", plugin->GetVersion().string());
	}

	auto* messaging = SKSE::GetMessagingInterface();
	if (!messaging) {
		spdlog::error("Failed to get SKSE MessagingInterface.");
		return false;
	}

	if (!messaging->RegisterListener(MessageHandler)) {
		spdlog::error("Failed to register SKSE message listener.");
		return false;
	}

	spdlog::info("{} loaded successfully.", PLUGIN_NAME);

	return true;
}