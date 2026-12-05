#include "api_MGP.h"

#include "mg_common.h"
#include "mgps4.h"

#include <stdlib.h>
#include <string.h>
#include <orbis/Pad.h>

#define PS4_WIDTH 1920
#define PS4_HEIGHT 1080
#define PS4_PAD_ID 0

struct MGP_Platform
{
	std::vector<MGP_Window*> windows;
	std::queue<MGP_Event> queued_events;
	bool connected = false;
	bool polled = false;
	uint32_t buttons = 0;
	uint8_t sticks[4] = { 128, 128, 128, 128 };
	uint8_t triggers[2] = { 0, 0 };
};

struct MGP_Window
{
	MGP_Platform* platform = nullptr;
};

struct MGP_Cursor
{
};

static const struct { uint32_t bit; MGControllerInput input; } s_buttons[] =
{
	{ ORBIS_PAD_BUTTON_CROSS, MGControllerInput::A },
	{ ORBIS_PAD_BUTTON_CIRCLE, MGControllerInput::B },
	{ ORBIS_PAD_BUTTON_SQUARE, MGControllerInput::X },
	{ ORBIS_PAD_BUTTON_TRIANGLE, MGControllerInput::Y },
	{ ORBIS_PAD_BUTTON_TOUCH_PAD, MGControllerInput::Back },
	{ ORBIS_PAD_BUTTON_OPTIONS, MGControllerInput::Start },
	{ ORBIS_PAD_BUTTON_L3, MGControllerInput::LeftStick },
	{ ORBIS_PAD_BUTTON_R3, MGControllerInput::RightStick },
	{ ORBIS_PAD_BUTTON_L1, MGControllerInput::LeftShoulder },
	{ ORBIS_PAD_BUTTON_R1, MGControllerInput::RightShoulder },
	{ ORBIS_PAD_BUTTON_UP, MGControllerInput::DpadUp },
	{ ORBIS_PAD_BUTTON_DOWN, MGControllerInput::DpadDown },
	{ ORBIS_PAD_BUTTON_LEFT, MGControllerInput::DpadLeft },
	{ ORBIS_PAD_BUTTON_RIGHT, MGControllerInput::DpadRight },
};

static void QueueController(MGP_Platform* platform, MGEventType type, MGControllerInput input, mgint value)
{
	MGP_Event event_;
	memset(&event_, 0, sizeof(event_));
	event_.Type = type;
	event_.Timestamp = 0;
	event_.Controller.Id = PS4_PAD_ID;
	event_.Controller.Input = input;
	event_.Controller.Value = value;
	platform->queued_events.push(event_);
}

static mgint StickValue(uint8_t value)
{
	return value >= 128 ? (value - 128) * 32767 / 127 : (value - 128) * 256;
}

static void PollPad(MGP_Platform* platform)
{
	uint32_t buttons = 0;
	uint8_t sticks[4], triggers[2];
	bool connected = mgps4_pad_read(&buttons, sticks, triggers);

	if (connected != platform->connected)
	{
		platform->connected = connected;
		platform->buttons = 0;
		memset(platform->sticks, 128, sizeof(platform->sticks));
		memset(platform->triggers, 0, sizeof(platform->triggers));
		QueueController(platform, connected ? MGEventType::ControllerAdded : MGEventType::ControllerRemoved, MGControllerInput::INVALID, 0);
	}
	if (!connected)
		return;

	for (auto& button : s_buttons)
	{
		if ((buttons & button.bit) != (platform->buttons & button.bit))
			QueueController(platform, MGEventType::ControllerStateChange, button.input, (buttons & button.bit) ? 1 : 0);
	}
	platform->buttons = buttons;

	static const MGControllerInput StickInputs[4] = { MGControllerInput::LeftStickX, MGControllerInput::LeftStickY, MGControllerInput::RightStickX, MGControllerInput::RightStickY };
	for (int i = 0; i < 4; i++)
	{
		// GamePadState wants up as +Y; the pad reports up as 0.
		if (sticks[i] != platform->sticks[i])
			QueueController(platform, MGEventType::ControllerStateChange, StickInputs[i], StickValue((i & 1) ? 255 - sticks[i] : sticks[i]));
		platform->sticks[i] = sticks[i];
	}

	static const MGControllerInput TriggerInputs[2] = { MGControllerInput::LeftTrigger, MGControllerInput::RightTrigger };
	for (int i = 0; i < 2; i++)
	{
		if (triggers[i] != platform->triggers[i])
			QueueController(platform, MGEventType::ControllerStateChange, TriggerInputs[i], triggers[i] * 32767 / 255);
		platform->triggers[i] = triggers[i];
	}
}

MGP_Platform* MGP_Platform_Create(MGGameRunBehavior& behavior)
{
	mgps4_system_init();
	behavior = MGGameRunBehavior::Synchronous;
	return new MGP_Platform();
}

void MGP_Platform_Destroy(MGP_Platform* platform)
{
	assert(platform != nullptr);

	for (auto window : platform->windows)
		delete window;

	delete platform;
}

const char* MGP_Platform_MakePath(const char* location, const char* path)
{
	assert(location != nullptr);
	assert(path != nullptr);

	if (!location[0] && path[0] != '/')
		location = "/app0";

	size_t length = strlen(path) + 1;
	if (location[0])
		length += strlen(location) + 1;

	char* fpath = (char*)malloc(length);
	fpath[0] = 0;
	if (location[0])
	{
		strcat(fpath, location);
		strcat(fpath, MG_PATH_SEPARATOR);
	}
	strcat(fpath, path);
	return fpath;
}

void MGP_Platform_BeforeInitialize(MGP_Platform* platform)
{
	assert(platform != nullptr);
}

MGMonoGamePlatform MGP_Platform_GetPlatform()
{
	return MGMonoGamePlatform::PlayStation4;
}

MGGraphicsBackend MGP_Platform_GetGraphicsBackend()
{
	return MGGraphicsBackend::OpenGL;
}

mgbool MGP_Platform_PollEvent(MGP_Platform* platform, MGP_Event& event_)
{
	assert(platform != nullptr);

	// The caller drains events once per frame, so the pad is sampled on the first call of each drain.
	if (platform->queued_events.empty() && !platform->polled)
	{
		PollPad(platform);
		platform->polled = true;
	}

	if (platform->queued_events.empty())
	{
		platform->polled = false;
		return false;
	}

	event_ = platform->queued_events.front();
	platform->queued_events.pop();
	return true;
}

void MGP_Platform_StartRunLoop(MGP_Platform* platform)
{
	assert(platform != nullptr);
	MG_NOT_IMPLEMEMTED;
}

mgbool MGP_Platform_BeforeRun(MGP_Platform* platform)
{
	assert(platform != nullptr);
	return true;
}

mgbool MGP_Platform_BeforeUpdate(MGP_Platform* platform)
{
	assert(platform != nullptr);
	return true;
}

mgbool MGP_Platform_BeforeDraw(MGP_Platform* platform)
{
	assert(platform != nullptr);
	return true;
}

MGP_Window* MGP_Window_Create(MGP_Platform* platform, mgint& width, mgint& height, const char* title)
{
	assert(platform != nullptr);

	// The PS4 always outputs the full screen.
	width = PS4_WIDTH;
	height = PS4_HEIGHT;

	auto window = new MGP_Window();
	window->platform = platform;
	platform->windows.push_back(window);
	return window;
}

void MGP_Window_Destroy(MGP_Window* window)
{
	assert(window != nullptr);
	mg_remove(window->platform->windows, window);
	delete window;
}

void MGP_Window_SetIconBitmap(MGP_Window* window, mgbyte* icon, mgint length)
{
}

void* MGP_Window_GetNativeHandle(MGP_Window* window)
{
	return window;
}

mgbool MGP_Window_GetAllowUserResizing(MGP_Window* window)
{
	return false;
}

void MGP_Window_SetAllowUserResizing(MGP_Window* window, mgbool allow)
{
}

mgbool MGP_Window_GetIsBorderless(MGP_Window* window)
{
	return true;
}

void MGP_Window_SetIsBorderless(MGP_Window* window, mgbool borderless)
{
}

void MGP_Window_SetTitle(MGP_Window* window, const char* title)
{
}

void MGP_Window_Show(MGP_Window* window, mgbool show)
{
}

void MGP_Window_GetPosition(MGP_Window* window, mgint& x, mgint& y)
{
	x = 0;
	y = 0;
}

void MGP_Window_SetPosition(MGP_Window* window, mgint x, mgint y)
{
}

void MGP_Window_SetClientSize(MGP_Window* window, mgint width, mgint height)
{
}

void MGP_Window_SetCursor(MGP_Window* window, MGP_Cursor* cursor)
{
}

mgint MGP_Window_ShowMessageBox(MGP_Window* window, const char* title, const char* description, const char** buttons, mgint count)
{
	// The dialog has no title line and at most two buttons.
	std::string text = title && title[0] ? std::string(title) + "\n\n" : std::string();
	text += description ? description : "";
	return mgps4_message_box(text.c_str(), count > 1 ? buttons[0] : nullptr, count > 1 ? buttons[1] : nullptr);
}

void MGP_Window_EnterFullScreen(MGP_Window* window, mgbool useHardwareModeSwitch)
{
}

void MGP_Window_ExitFullScreen(MGP_Window* window)
{
}

void MGP_Mouse_SetVisible(MGP_Platform* platform, mgbool visible)
{
}

void MGP_Mouse_WarpPosition(MGP_Window* window, mgint x, mgint y)
{
}

MGP_Cursor* MGP_Cursor_Create(MGSystemCursor cursor)
{
	return new MGP_Cursor();
}

MGP_Cursor* MGP_Cursor_CreateCustom(mgbyte* rgba, mgint width, mgint height, mgint originx, mgint originy)
{
	return new MGP_Cursor();
}

void MGP_Cursor_Destroy(MGP_Cursor* cursor)
{
	delete cursor;
}

mgint MGP_GamePad_GetMaxSupported()
{
	return 1;
}

void MGP_GamePad_GetCaps(MGP_Platform* platform, mgint identifer, MGP_ControllerCaps* caps)
{
	assert(platform != nullptr);

	if (identifer != PS4_PAD_ID || !platform->connected)
	{
		caps->Identifier = nullptr;
		caps->DisplayName = nullptr;
		caps->GamePadType = MGGamePadType::Unknown;
		caps->InputFlags = 0;
		caps->HasLeftVibrationMotor = false;
		caps->HasRightVibrationMotor = false;
		caps->HasVoiceSupport = false;
		return;
	}

	static char Identifier[] = "PS4DualShock4";
	static char DisplayName[] = "DUALSHOCK 4";
	caps->Identifier = Identifier;
	caps->DisplayName = DisplayName;
	caps->GamePadType = MGGamePadType::GamePad;
	caps->HasLeftVibrationMotor = true;
	caps->HasRightVibrationMotor = true;
	caps->HasVoiceSupport = false;
	caps->InputFlags = 0;
	for (auto& button : s_buttons)
		caps->InputFlags |= 1u << (uint32_t)button.input;
	for (int input = (int)MGControllerInput::LeftStickX; input <= (int)MGControllerInput::RightTrigger; input++)
		caps->InputFlags |= 1u << input;
}

mgbool MGP_GamePad_SetVibration(MGP_Platform* platform, mgint identifer, mgfloat leftMotor, mgfloat rightMotor, mgfloat leftTrigger, mgfloat rightTrigger)
{
	assert(platform != nullptr);
	if (identifer != PS4_PAD_ID || !platform->connected)
		return false;
	mgps4_pad_vibrate((uint8_t)(leftMotor * 255), (uint8_t)(rightMotor * 255));
	return true;
}
