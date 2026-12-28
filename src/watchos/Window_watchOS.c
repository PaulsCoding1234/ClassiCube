/*
Window, input and platform backend for Apple Watch
	The native app (see misc/watchos) displays the frames and collects the input, since watchOS
	apps must use SwiftUI - there is no public UIView, OpenGL or Metal API available on watchOS

	The engine runs on its own thread, so everything from the native app goes through a queue
Copyright 2014-2025 ClassiCube | Licensed under BSD-3
*/
#include "../Core.h"
#ifdef CC_BUILD_WATCHOS
#define CC_NO_CURSOR
#define CC_ALWAYS_FULLSCREEN
#include "../_WindowBase.h"
#include "../Bitmap.h"
#include "../Audio.h"
#include "../Block.h"
#include "../Camera.h"
#include "../Chat.h"
#include "../Deflate.h"
#include "../Entity.h"
#include "../Errors.h"
#include "../Event.h"
#include "../ExtMath.h"
#include "../Formats.h"
#include "../Funcs.h"
#include "../Game.h"
#include "../Graphics.h"
#include "../Gui.h"
#include "../InputHandler.h"
#include "../Inventory.h"
#include "../Options.h"
#include "../Server.h"
#include "../Stream.h"
#include "../String_.h"
#include "../Utils.h"
#include "../World.h"
#include "CCWatch.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#define AUTOSAVE_PATH "maps/autosave.cw"
#define AUTOSAVE_TEMP "maps/autosave.tmp"
#define PLAYER_PATH   "autosave-player.dat"

static struct CCWatchCallbacks callbacks;
static char data_dir[1024], texture_pack[1024], sound_pack[1024];
static int screen_width, screen_height, bottom_inset;


/*########################################################################################################################*
*-------------------------------------------------------Event queue-------------------------------------------------------*
*#########################################################################################################################*/
enum WatchEventType { 
	EVENT_TOUCH_DOWN, EVENT_TOUCH_MOVE, EVENT_TOUCH_UP, EVENT_BUTTON, EVENT_SCROLL, EVENT_TEXT, EVENT_TEXT_CANCEL, EVENT_MUSIC 
};
struct WatchEvent { int type, x, y; };
#define MAX_EVENTS 128

/* Guards all of the fields below */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  cond = PTHREAD_COND_INITIALIZER;
static struct WatchEvent events[MAX_EVENTS];
static int events_count;
static char  pending_text[STRING_SIZE * 4];
static float stick_turn, stick_walk;
static cc_bool app_active = true, app_saved, dialog_open, waiting_resume;

static void Queue_Add(int type, int x, int y) {
	struct WatchEvent* last;
	pthread_mutex_lock(&lock);
	last = events_count ? &events[events_count - 1] : NULL;

	if (type == EVENT_TOUCH_MOVE && last && last->type == EVENT_TOUCH_MOVE) {
		/* Only the most recent position matters */
		last->x = x; last->y = y;
	} else if (events_count < MAX_EVENTS) {
		events[events_count].type = type;
		events[events_count].x    = x;
		events[events_count].y    = y;
		events_count++;
	}
	pthread_mutex_unlock(&lock);
}

void CCWatch_TouchDown(int x, int y) { Queue_Add(EVENT_TOUCH_DOWN, x, y); }
void CCWatch_TouchMove(int x, int y) { Queue_Add(EVENT_TOUCH_MOVE, x, y); }
void CCWatch_TouchUp(int x, int y)   { Queue_Add(EVENT_TOUCH_UP,   x, y); }
void CCWatch_Scroll(int steps)       { Queue_Add(EVENT_SCROLL, steps, 0); }
void CCWatch_CancelText(void)        { Queue_Add(EVENT_TEXT_CANCEL, 0, 0); }
void CCWatch_MusicProgress(int downloaded, int total) { Queue_Add(EVENT_MUSIC, downloaded, total); }

void CCWatch_SetButton(enum CCWatchButton btn, bool pressed) { 
	Queue_Add(EVENT_BUTTON, btn, pressed); 
}

void CCWatch_SetStick(float turn, float walk) {
	pthread_mutex_lock(&lock);
	stick_turn = turn;
	stick_walk = walk;
	pthread_mutex_unlock(&lock);
}

void CCWatch_SubmitText(const char* text) {
	pthread_mutex_lock(&lock);
	strlcpy(pending_text, text, sizeof(pending_text));
	pthread_mutex_unlock(&lock);
	Queue_Add(EVENT_TEXT, 0, 0);
}

/* Changes a boolean, then wakes up any threads waiting for it to change */
static void SignalFlag(cc_bool* flag, cc_bool value) {
	pthread_mutex_lock(&lock);
	*flag = value;
	pthread_cond_broadcast(&cond);
	pthread_mutex_unlock(&lock);
}

static void WaitFlag(cc_bool* flag, cc_bool value) {
	pthread_mutex_lock(&lock);
	while (*flag != value) pthread_cond_wait(&cond, &lock);
	pthread_mutex_unlock(&lock);
}

void CCWatch_DialogClosed(void) { SignalFlag(&dialog_open,    false); }
void CCWatch_Resume(void)       { SignalFlag(&waiting_resume, false); }

void CCWatch_SetActive(bool active) {
	pthread_mutex_lock(&lock);
	app_active = active;
	app_saved  = false;
	pthread_cond_broadcast(&cond);
	pthread_mutex_unlock(&lock);
}

bool CCWatch_WaitSaved(int timeoutMS) {
	struct timeval now;
	struct timespec end;
	bool saved;

	gettimeofday(&now, NULL);
	end.tv_sec  = now.tv_sec + timeoutMS / 1000;
	end.tv_nsec = now.tv_usec * 1000 + (timeoutMS % 1000) * 1000000;
	if (end.tv_nsec >= 1000000000) { end.tv_sec++; end.tv_nsec -= 1000000000; }

	pthread_mutex_lock(&lock);
	while (!app_saved && !app_active) {
		if (pthread_cond_timedwait(&cond, &lock, &end) == ETIMEDOUT) break;
	}
	saved = app_saved;
	pthread_mutex_unlock(&lock);
	return saved;
}


/*########################################################################################################################*
*--------------------------------------------------------Autosaving-------------------------------------------------------*
*#########################################################################################################################*/
/* watchOS suspends apps (and later kills them) whenever the wrist is lowered, */
/*  so the world must be automatically saved to avoid constantly losing progress */
static cc_result WriteAutosave(struct GZipState* state) {
	struct Stream stream, compStream;
	cc_result res, closeRes;

	if ((res = Stream_CreatePath(&stream, FILEPATH_RAW(AUTOSAVE_TEMP)))) return res;
	GZip_MakeStream(&compStream, state, &stream);

	res = Cw_Save(&compStream);
	if (!res) res = compStream.Close(&compStream);
	
	closeRes = stream.Close(&stream);
	return res ? res : closeRes;
}

/* .cw maps only store the player's position in whole blocks, which can result in the player */
/*  being stuck inside of a wall when the map is loaded again. So store the exact state separately */
#define PLAYER_STATE_VERSION 1
struct PlayerState {
	cc_uint32 version;
	cc_int32 width, height, length;
	Vec3 pos;
	float yaw, pitch;
	cc_int32 flying, selectedIndex;
	BlockID hotbar[INVENTORY_BLOCKS_PER_HOTBAR];
};

static void SavePlayerState(void) {
	struct LocalPlayer* p = &LocalPlayer_Instances[0];
	struct PlayerState state;
	FILE* file;
	int i;

	Mem_Set(&state, 0, sizeof(state));
	state.version = PLAYER_STATE_VERSION;
	state.width   = World.Width; 
	state.height  = World.Height; 
	state.length  = World.Length;
	state.pos     = p->Base.Position;
	state.yaw     = p->Base.Yaw;
	state.pitch   = p->Base.Pitch;
	state.flying  = p->Hacks.Flying;
	state.selectedIndex = Inventory.SelectedIndex;
	for (i = 0; i < INVENTORY_BLOCKS_PER_HOTBAR; i++) state.hotbar[i] = Inventory_Get(i);

	file = fopen(PLAYER_PATH, "wb");
	if (!file) return;
	fwrite(&state, sizeof(state), 1, file);
	fclose(file);
}

static void LoadPlayerState(void) {
	struct LocalPlayer* p = &LocalPlayer_Instances[0];
	struct LocationUpdate update;
	struct PlayerState state;
	size_t count;
	FILE* file;
	int i;

	file = fopen(PLAYER_PATH, "rb");
	if (!file) return;
	count = fread(&state, sizeof(state), 1, file);
	fclose(file);

	if (count != 1 || state.version != PLAYER_STATE_VERSION) return;
	if (state.width != World.Width || state.height != World.Height || state.length != World.Length) return;

	update.flags = LU_HAS_POS | LU_HAS_YAW | LU_HAS_PITCH;
	update.pos   = state.pos;
	update.yaw   = state.yaw;
	update.pitch = state.pitch;
	p->Base.VTABLE->SetLocation(&p->Base, &update);
	HacksComp_SetFlying(&p->Hacks, state.flying != 0);

	for (i = 0; i < INVENTORY_BLOCKS_PER_HOTBAR; i++) 
	{
		if (state.hotbar[i] < BLOCK_COUNT) Inventory_Set(i, state.hotbar[i]);
	}
	if (state.selectedIndex >= 0 && state.selectedIndex < INVENTORY_BLOCKS_PER_HOTBAR) {
		Inventory_SetSelectedIndex(state.selectedIndex);
	}
}

static void Autosave(void) {
	struct GZipState* state;
	cc_result res;
	if (!World.Loaded || !World.Blocks) return;

	state = (struct GZipState*)Mem_TryAlloc(1, sizeof(struct GZipState));
	if (!state) return;
	res = WriteAutosave(state);
	Mem_Free(state);

	/* Only replace the previous save once the new one is known to be good */
	if (!res && rename(AUTOSAVE_TEMP, AUTOSAVE_PATH) == -1) res = errno;
	if (res) { Logger_SysWarn(res, "autosaving world"); return; }

	SavePlayerState();
	World.LastSave = Game.Time;
	Platform_LogConst("Autosaved world");
}


/*########################################################################################################################*
*----------------------------------------------------------Input----------------------------------------------------------*
*#########################################################################################################################*/
#define TOUCH_ID 1
/* Turning speed when stick is fully left or right, in units of finger movement per second */
#define STICK_TURN_SPEED 330.0f
/* Fingers are big compared to the screen, so be lenient about what counts as a tap */
#define TAP_LEEWAY 14

static int touch_begX, touch_begY;
static cc_bool touch_moved;
static float turn_leftover, cur_walk;

static void ProcessTouchMove(int x, int y) {
	if (!touch_moved && Input.RawMode) {
		if (Math_AbsI(x - touch_begX) <= TAP_LEEWAY && Math_AbsI(y - touch_begY) <= TAP_LEEWAY) return;
	}
	touch_moved = true;
	Input_UpdateTouch(TOUCH_ID, x, y);
}

static void SetKey(int key, cc_bool pressed) { Input_Set(key, pressed); }

static void ProcessButton(int btn, cc_bool pressed) {
	switch (btn)
	{
	case CCWATCH_BTN_UP:
		/* Same button is used for both jumping and flying up */
		SetKey(KeyBind_Mappings[BIND_JUMP].button1,   pressed);
		SetKey(KeyBind_Mappings[BIND_FLY_UP].button1, pressed);
		break;
	case CCWATCH_BTN_DOWN:
		SetKey(KeyBind_Mappings[BIND_FLY_DOWN].button1, pressed);
		break;
	case CCWATCH_BTN_FLY:
		SetKey(KeyBind_Mappings[BIND_FLY].button1, pressed);
		break;
	case CCWATCH_BTN_MODE:
		if (!pressed) break;
		/* Holding always does the opposite of tapping */
		if (Input_TapMode == INPUT_MODE_PLACE) {
			Input_TapMode  = INPUT_MODE_DELETE;
			Input_HoldMode = INPUT_MODE_PLACE;
		} else {
			Input_TapMode  = INPUT_MODE_PLACE;
			Input_HoldMode = INPUT_MODE_DELETE;
		}
		break;
	case CCWATCH_BTN_MENU:
		SetKey(CCKEY_ESCAPE, pressed);
		break;
	}
}

static void ProcessMusic(int downloaded, int total) {
	if (downloaded == 0)     Chat_Add1("&eDownloading music.. (%i songs)", &total);
	if (downloaded == total) Chat_AddRaw("&eAll music has been downloaded");

	/* Music stops when there are no songs, so must be started again. (does nothing if already playing) */
	if (downloaded && Audio_MusicVolume) Audio_SetMusic(Audio_MusicVolume);
}

static void ProcessText(void) {
	char raw[sizeof(pending_text)];
	cc_string str; char strBuffer[STRING_SIZE * 4];

	pthread_mutex_lock(&lock);
	Mem_Copy(raw, pending_text, sizeof(raw));
	pthread_mutex_unlock(&lock);

	String_InitArray(str, strBuffer);
	String_AppendUtf8(&str, raw, String_Length(raw));
	Event_RaiseString(&InputEvents.TextChanged, &str);
}

static void ProcessEvent(const struct WatchEvent* e) {
	switch (e->type)
	{
	case EVENT_TOUCH_DOWN:
		touch_begX  = e->x; touch_begY = e->y;
		touch_moved = false;
		Input_AddTouch(TOUCH_ID, e->x, e->y);
		break;
	case EVENT_TOUCH_MOVE:
		ProcessTouchMove(e->x, e->y);
		break;
	case EVENT_TOUCH_UP:
		ProcessTouchMove(e->x, e->y);
		if (touch_moved) {
			Input_RemoveTouch(TOUCH_ID, e->x, e->y);
		} else {
			Input_RemoveTouch(TOUCH_ID, touch_begX, touch_begY);
		}
		break;
	case EVENT_BUTTON:
		ProcessButton(e->x, e->y);
		break;
	case EVENT_SCROLL:
		Mouse_ScrollVWheel((float)e->x);
		break;
	case EVENT_TEXT:
		ProcessText();
		/* fallthrough */
	case EVENT_TEXT_CANCEL:
		DisplayInfo.ShowingSoftKeyboard = false;
		break;
	case EVENT_MUSIC:
		ProcessMusic(e->x, e->y);
		break;
	}
}

/* There's usually only one finger on the screen, so the stick must be able to both walk and turn */
static void ProcessStick(float turn, float walk, float delta) {
	float amount;
	int whole;
	cur_walk = walk;
	if (!Input.RawMode || turn == 0.0f) { turn_leftover = 0.0f; return; }

	amount = turn * STICK_TURN_SPEED * min(delta, 0.1f) + turn_leftover;
	whole  = (int)amount;
	turn_leftover = amount - whole;
	if (whole) Event_RaiseRawMove(&PointerEvents.RawMoved, (float)whole, 0.0f);
}

static void WatchInput_GetMovement(struct LocalPlayer* p, float* xMoving, float* zMoving) {
	*zMoving -= cur_walk;
}
static struct LocalPlayerInput watchInput = { WatchInput_GetMovement };

/* Pauses the game until the app is active again */
static void WaitUntilActive(void) {
	Input_Clear();
	cur_walk = 0.0f;
	Autosave();
	SignalFlag(&app_saved, true);

	/* Also pauses the music */
	Window_Main.Inactive = true;
	WaitFlag(&app_active, true);
	Window_Main.Inactive = false;
}

void Window_ProcessEvents(float delta) {
	struct WatchEvent queue[MAX_EVENTS];
	float turn, walk;
	cc_bool active;
	int i, count;

	pthread_mutex_lock(&lock);
	count  = events_count;
	Mem_Copy(queue, events, count * sizeof(struct WatchEvent));
	events_count = 0;
	turn   = stick_turn;
	walk   = stick_walk;
	active = app_active;
	pthread_mutex_unlock(&lock);

	for (i = 0; i < count; i++) ProcessEvent(&queue[i]);
	ProcessStick(turn, walk, delta);
	if (!active) WaitUntilActive();
}

void Gamepads_PreInit(void) { }
void Gamepads_Init(void)    { }
void Gamepads_Process(float delta) { }

void Clipboard_GetText(cc_string* value)       { }
void Clipboard_SetText(const cc_string* value) { }


/*########################################################################################################################*
*----------------------------------------------------------Window---------------------------------------------------------*
*#########################################################################################################################*/
/* Menus are designed for a window that is at least this wide */
#define MENU_WIDTH 640.0f

void Window_PreInit(void) {
	DisplayInfo.CursorVisible = true;
}

void Window_Init(void) {
	float scale = screen_width / MENU_WIDTH;
	Input_SetTouchMode(true);
	Input.Sources = INPUT_SOURCE_NORMAL;
	Gui_SetTouchUI(true);

	DisplayInfo.Depth  = 32;
	DisplayInfo.ScaleX = scale;
	DisplayInfo.ScaleY = scale;
	DisplayInfo.Width  = screen_width;
	DisplayInfo.Height = screen_height;
	/* Avoid the rounded corners of the screen */
	DisplayInfo.ContentOffsetX = 8;
	DisplayInfo.ContentOffsetY = bottom_inset;
}

void Window_Free(void) { }

void Window_Create2D(int width, int height) { Window_Create3D(width, height); }
void Window_Create3D(int width, int height) {
	Window_Main.Is3D       = true;
	Window_Main.Exists     = true;
	Window_Main.Focused    = true;
	Window_Main.Handle.val = 1;
	Window_Main.Width      = screen_width;
	Window_Main.Height     = screen_height;
	Window_Main.UIScaleX   = DEFAULT_UI_SCALE_X;
	Window_Main.UIScaleY   = DEFAULT_UI_SCALE_Y;
	/* Native text input covers the whole screen */
	Window_Main.SoftKeyboard        = SOFT_KEYBOARD_SHIFT;
	Window_Main.SoftKeyboardInstant = false;
}

void Window_Destroy(void) { }
void Window_RequestClose(void) { Event_RaiseVoid(&WindowEvents.Closing); }
void Window_LockLandscapeOrientation(cc_bool lock) { }

static void ShowDialogCore(const char* title, const char* msg) {
	Platform_LogConst(title);
	Platform_LogConst(msg);

	SignalFlag(&dialog_open, true);
	callbacks.OnDialog(title, msg);
	WaitFlag(&dialog_open, false);
}

cc_result Window_OpenFileDialog(const struct OpenFileDialogArgs* args) { return ERR_NOT_SUPPORTED; }
cc_result Window_SaveFileDialog(const struct SaveFileDialogArgs* args) { return ERR_NOT_SUPPORTED; }

void OnscreenKeyboard_Open(struct OpenKeyboardArgs* args) {
	char text[NATIVE_STR_LEN];
	String_EncodeUtf8(text, args->text);

	DisplayInfo.ShowingSoftKeyboard = true;
	callbacks.OnOpenKeyboard(text, args->placeholder);
}
void OnscreenKeyboard_SetText(const cc_string* text) { }

void OnscreenKeyboard_Close(void) {
	if (!DisplayInfo.ShowingSoftKeyboard) return;
	DisplayInfo.ShowingSoftKeyboard = false;
	callbacks.OnCloseKeyboard();
}


/*########################################################################################################################*
*-------------------------------------------------------Framebuffer-------------------------------------------------------*
*#########################################################################################################################*/
/* Limit to 30 FPS by default, to avoid needlessly draining the watch's battery */
#define FRAME_TIME_US 33333
static cc_uint64 last_frame;

void Window_AllocFramebuffer(struct Bitmap* bmp, int width, int height) {
	bmp->width  = width;
	bmp->height = height;
	bmp->scan0  = (BitmapCol*)Mem_Alloc(width * height, BITMAPCOLOR_SIZE, "window pixels");
}

void Window_FreeFramebuffer(struct Bitmap* bmp) { 
	Mem_Free(bmp->scan0); 
	bmp->scan0 = NULL;
}

static int GetStateFlags(void) {
	struct HacksComp* hacks = &LocalPlayer_Instances[0].Hacks;
	int flags = 0;

	if (Gui.InputGrab)                      flags |= CCWATCH_IN_MENU;
	if (hacks->Flying || hacks->Noclip)     flags |= CCWATCH_FLYING;
	if (Input_TapMode == INPUT_MODE_DELETE) flags |= CCWATCH_DELETING;
	if (!World.Loaded)                      flags |= CCWATCH_LOADING;
	return flags | (Inventory.SelectedIndex << CCWATCH_SLOT_SHIFT);
}

static void LimitFrameRate(void) {
	cc_uint64 elapsed = Stopwatch_ElapsedMicroseconds(last_frame, Stopwatch_Measure());
	if (elapsed < FRAME_TIME_US) usleep((useconds_t)(FRAME_TIME_US - elapsed));
	last_frame = Stopwatch_Measure();
}

void Window_DrawFramebuffer(Rect2D r, struct Bitmap* bmp) {
	/* Pixels must be copied, as SwiftUI may still be displaying this frame when next frame is being drawn */
	CFDataRef data = CFDataCreate(NULL, (const UInt8*)bmp->scan0, bmp->width * bmp->height * BITMAPCOLOR_SIZE);
	CGDataProviderRef provider = CGDataProviderCreateWithCFData(data);
	CGColorSpaceRef colors     = CGColorSpaceCreateDeviceRGB();

	CGImageRef image = CGImageCreate(bmp->width, bmp->height, 8, 32, bmp->width * BITMAPCOLOR_SIZE, colors,
									kCGBitmapByteOrder32Host | kCGImageAlphaNoneSkipFirst, provider, NULL, false, 
									kCGRenderingIntentDefault);
	if (image) callbacks.OnFrame(image, GetStateFlags());

	CGImageRelease(image);
	CGColorSpaceRelease(colors);
	CGDataProviderRelease(provider);
	CFRelease(data);
	LimitFrameRate();
}


/*########################################################################################################################*
*---------------------------------------------------------Platform--------------------------------------------------------*
*#########################################################################################################################*/
void Platform_Log(const char* msg, int len) {
	fprintf(stderr, "%.*s\n", len, msg);
}

cc_result Platform_SetDefaultCurrentDirectory(void) {
	mkdir(data_dir, S_IRWXU | S_IRWXG | S_IROTH | S_IXOTH);
	return chdir(data_dir) == -1 ? errno : 0;
}

void Platform_ShareScreenshot(const cc_string* filename) { }
void Directory_GetCachePath(cc_string* path) { }
cc_result Process_StartOpen(const cc_string* args) { return ERR_NOT_SUPPORTED; }

const struct UpdaterInfo Updater_Info = { "&eRebuild the app to update", 0 };
cc_bool Updater_Clean(void) { return true; }
cc_result Updater_GetBuildTime(cc_uint64* t)   { return ERR_NOT_SUPPORTED; }
cc_result Updater_Start(const char** action)   { *action = "Updating game"; return ERR_NOT_SUPPORTED; }
cc_result Updater_MarkExecutable(void)         { return 0; }
cc_result Updater_SetNewBuildTime(cc_uint64 t) { return ERR_NOT_SUPPORTED; }


/*########################################################################################################################*
*-----------------------------------------------------Main entrypoint-----------------------------------------------------*
*#########################################################################################################################*/
#include "../main_impl.h"
/* The 3D world renderer and texture pack loading use quite a bit of stack space */
#define ENGINE_STACK_SIZE (2 * 1024 * 1024)

/* Uses assets bundled with the app, so nothing needs to be downloaded */
static void InstallAsset(const char* srcPath, const char* dir, const char* dstPath) {
	char buffer[4096];
	ssize_t count;
	int src, dst;
	if (!Utils_EnsureDirectory(dir)) return;

	src = open(srcPath, O_RDONLY);
	if (src == -1) { Logger_SysWarn(errno, "opening bundled assets"); return; }

	dst = open(dstPath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (dst != -1) {
		while ((count = read(src, buffer, sizeof(buffer))) > 0) 
		{
			if (write(dst, buffer, count) != count) break;
		}
		close(dst);
	}
	close(src);
}

static void DefaultOption(const char* key, const char* value) {
	cc_string str;
	if (Options_UNSAFE_Get(key, &str)) return;

	str = String_FromReadonly(value);
	Options_Set(key, &str);
}

/* Different defaults that make more sense for a tiny screen and slow CPU */
static void SetDefaultOptions(void) {
	DefaultOption(OPT_VIEW_DISTANCE,   "64");
	DefaultOption(OPT_SENSITIVITY,     "90");
	/* Screen is taller than it is wide, so 70 feels very zoomed in */
	DefaultOption(OPT_FIELD_OF_VIEW,   "90");
	DefaultOption(OPT_HOTBAR_SCALE,    "2.7");
	DefaultOption(OPT_INVENTORY_SCALE, "3.0");
	DefaultOption(OPT_CROSSHAIR_SCALE, "1.0");
	DefaultOption(OPT_SHOW_FPS,        "False");
	DefaultOption(OPT_CHATLINES,       "4");
	DefaultOption(OPT_CHAT_SCALE,      "2.5");
	/* So that the jump button isn't needed for walking up hills */
	DefaultOption(OPT_FULL_BLOCK_STEP, "True");
}

static void PlayGame(void) {
	static const cc_string autosave = String_FromConst(AUTOSAVE_PATH);
	Options_Get(LOPT_USERNAME, &Game_Username, DEFAULT_USERNAME);

	SP_AutoloadMap.length = 0;
	if (File_Exists(FILEPATH_RAW(AUTOSAVE_PATH))) String_Copy(&SP_AutoloadMap, &autosave);

	Game_Setup();
	if (SP_AutoloadMap.length && World.Loaded) LoadPlayerState();
	LocalPlayerInput_Add(&watchInput);
	while (Game_Running) { Game_RenderFrame(); }

	Autosave();
	LocalPlayerInput_Remove(&watchInput);
	Game_Free();
	Window_Destroy();
}

static void* EngineThread(void* arg) {
	pthread_setname_np("ClassiCube engine");
	SetupProgram(0, NULL);
	InstallAsset(texture_pack, "texpacks", "texpacks/default.zip");
	InstallAsset(sound_pack,   "audio",    "audio/default.zip");
	SetDefaultOptions();

	for (;;)
	{
		PlayGame();
		SignalFlag(&waiting_resume, true);
		callbacks.OnQuit();
		WaitFlag(&waiting_resume, false);
	}
	return NULL;
}

void Watch_SetAudioEnabled(bool enabled) { callbacks.OnAudioEnabled(enabled); }
void Watch_RequestMusic(void)            { callbacks.OnMusicNeeded(); }

void CCWatch_Start(const char* dataDir, const char* texturePack, const char* soundPack,
					int width, int height, int bottomInset, struct CCWatchCallbacks cbs) {
	pthread_attr_t attr;
	pthread_t thread;

	strlcpy(data_dir,     dataDir,     sizeof(data_dir));
	strlcpy(texture_pack, texturePack, sizeof(texture_pack));
	strlcpy(sound_pack,   soundPack,   sizeof(sound_pack));
	screen_width  = width;
	screen_height = height;
	bottom_inset  = bottomInset;
	callbacks     = cbs;

	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, ENGINE_STACK_SIZE);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	pthread_attr_set_qos_class_np(&attr, QOS_CLASS_USER_INTERACTIVE, 0);
	pthread_create(&thread, &attr, EngineThread, NULL);
	pthread_attr_destroy(&attr);
}
#endif
