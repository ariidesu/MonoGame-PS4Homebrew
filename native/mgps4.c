#include <stdint.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <orbis/libkernel.h>
#include <orbis/Sysmodule.h>
#include <orbis/SystemService.h>
#include <orbis/UserService.h>
#include <orbis/Pad.h>
#include <orbis/CommonDialog.h>
#include <orbis/ImeDialog.h>
#include <orbis/MsgDialog.h>
#include "mgps4.h"

static int s_pad = -1;
static int s_user = -1;
// The IME works in UTF-16; OpenOrbis declares its buffers wchar_t, which is 4 bytes here.
static uint16_t s_imeText[MGPS4_IME_MAX_LENGTH + 1];
static uint16_t s_imeTitle[64];
static bool s_imeOpen;

void mgps4_log(const char *format, ...)
{
	char text[512];
	va_list args;
	va_start(args, format);
	vsnprintf(text, sizeof(text), format, args);
	va_end(args);
	sceKernelDebugOutText(0, text);
}

void mgps4_log_text(const char *text)
{
	sceKernelDebugOutText(0, text);
}

void mgps4_system_init(void)
{
	static bool done;
	if (done) return;
	done = true;
	sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SYSTEM_SERVICE);
	sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_USER_SERVICE);
	sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_VIDEO_OUT);
	sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_PAD);
	sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_AUDIOOUT);
	sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_COMMON_DIALOG);
	sceSysmoduleLoadModule(ORBIS_SYSMODULE_IME_DIALOG);
	sceSysmoduleLoadModule(ORBIS_SYSMODULE_MESSAGE_DIALOG);
	OrbisUserServiceInitializeParams userParams;
	userParams.priority = ORBIS_KERNEL_PRIO_FIFO_LOWEST;
	sceUserServiceInitialize(&userParams);
	sceUserServiceGetInitialUser(&s_user);
	sceCommonDialogInitialize();
	sceSystemServiceHideSplashScreen();
	if (scePadInit() == 0)
		s_pad = scePadOpen(s_user, ORBIS_PAD_PORT_TYPE_STANDARD, 0, 0);
}

bool mgps4_ime_open(const uint16_t *title, const uint16_t *text, int maxLength)
{
	if (s_imeOpen) return false;
	if (maxLength <= 0 || maxLength > MGPS4_IME_MAX_LENGTH) maxLength = MGPS4_IME_MAX_LENGTH;
	memset(s_imeText, 0, sizeof(s_imeText));
	for (int i = 0; text && text[i] && i < maxLength; i++) s_imeText[i] = text[i];
	memset(s_imeTitle, 0, sizeof(s_imeTitle));
	for (int i = 0; title && title[i] && i < 63; i++) s_imeTitle[i] = title[i];
	OrbisImeDialogSetting setting;
	memset(&setting, 0, sizeof(setting));
	setting.userId = (uint32_t)s_user;
	setting.type = ORBIS_TYPE_DEFAULT;
	setting.supportedLanguages = 0;
	setting.enterLabel = ORBIS_BUTTON_LABEL_DEFAULT;
	setting.maxTextLength = (uint32_t)maxLength;
	setting.inputTextBuffer = (wchar_t *)s_imeText;
	setting.horizontalAlignment = ORBIS_H_CENTER;
	setting.verticalAlignment = ORBIS_V_CENTER;
	setting.posx = 960;
	setting.posy = 540;
	setting.title = (const wchar_t *)s_imeTitle;
	int result = sceImeDialogInit(&setting, NULL);
	if (result < 0)
	{
		mgps4_log("mgps4: sceImeDialogInit failed 0x%x\n", result);
		return false;
	}
	s_imeOpen = true;
	return true;
}

int mgps4_ime_poll(uint16_t *text, int capacity)
{
	if (!s_imeOpen) return MGPS4_IME_CLOSED;
	OrbisDialogStatus status = sceImeDialogGetStatus();
	if (status == ORBIS_DIALOG_STATUS_RUNNING) return MGPS4_IME_RUNNING;
	OrbisDialogResult result;
	memset(&result, 0, sizeof(result));
	int got = status == ORBIS_DIALOG_STATUS_STOPPED ? sceImeDialogGetResult(&result) : -1;
	sceImeDialogTerm();
	s_imeOpen = false;
	if (got < 0 || result.endstatus != ORBIS_DIALOG_OK) return MGPS4_IME_CLOSED;
	int length = 0;
	while (length < capacity && s_imeText[length]) { text[length] = s_imeText[length]; length++; }
	return length;
}

int mgps4_message_box(const char *text, const char *button1, const char *button2)
{
	int result = sceMsgDialogInitialize();
	if (result < 0)
	{
		mgps4_log("mgps4: sceMsgDialogInitialize failed 0x%x\n", result);
		return -1;
	}
	OrbisMsgDialogButtonsParam buttons;
	memset(&buttons, 0, sizeof(buttons));
	buttons.msg1 = button1;
	buttons.msg2 = button2;
	OrbisMsgDialogUserMessageParam message;
	memset(&message, 0, sizeof(message));
	message.buttonType = button2 ? ORBIS_MSG_DIALOG_BUTTON_TYPE_2BUTTONS : ORBIS_MSG_DIALOG_BUTTON_TYPE_OK;
	message.msg = text;
	message.buttonsParam = button2 ? &buttons : NULL;
	OrbisMsgDialogParam param;
	memset(&param, 0, sizeof(param));
	param.baseParam.size = sizeof(param.baseParam);
	// The dialog library checks the magic against the base param's address.
	param.baseParam.magic = (uint32_t)(ORBIS_COMMON_DIALOG_MAGIC_NUMBER + (uintptr_t)&param.baseParam);
	param.size = sizeof(param);
	param.mode = ORBIS_MSG_DIALOG_MODE_USER_MSG;
	param.userMsgParam = &message;
	param.userId = s_user;
	result = sceMsgDialogOpen(&param);
	int pressed = -1;
	if (result < 0)
		mgps4_log("mgps4: sceMsgDialogOpen failed 0x%x\n", result);
	else
	{
		while (sceMsgDialogUpdateStatus() == ORBIS_COMMON_DIALOG_STATUS_RUNNING)
			sceKernelUsleep(16 * 1000);
		OrbisMsgDialogResult dialogResult;
		memset(&dialogResult, 0, sizeof(dialogResult));
		if (sceMsgDialogGetResult(&dialogResult) == 0 && dialogResult.result == ORBIS_COMMON_DIALOG_RESULT_OK)
			pressed = dialogResult.buttonId == ORBIS_MSG_DIALOG_BUTTON_ID_BUTTON2 ? 1 : 0;
	}
	sceMsgDialogTerminate();
	return pressed;
}

bool mgps4_pad_read(uint32_t *buttons, uint8_t sticks[4], uint8_t triggers[2])
{
	OrbisPadData data;
	if (s_pad < 0 || scePadReadState(s_pad, &data) != 0 || !data.connected) return false;
	*buttons = data.buttons;
	sticks[0] = data.leftStick.x;
	sticks[1] = data.leftStick.y;
	sticks[2] = data.rightStick.x;
	sticks[3] = data.rightStick.y;
	triggers[0] = data.analogButtons.l2;
	triggers[1] = data.analogButtons.r2;
	return true;
}

void mgps4_pad_vibrate(uint8_t large, uint8_t small)
{
	if (s_pad < 0) return;
	OrbisPadVibeParam param;
	param.lgMotor = large;
	param.smMotor = small;
	scePadSetVibration(s_pad, &param);
}
