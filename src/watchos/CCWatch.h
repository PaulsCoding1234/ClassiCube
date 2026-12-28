#ifndef CC_WATCH_H
#define CC_WATCH_H
/*
Interface between the native SwiftUI watch app and the ClassiCube engine
	NOTE: Deliberately doesn't include any ClassiCube headers, as this is also the Swift bridging header
Copyright 2014-2025 ClassiCube | Licensed under BSD-3
*/
#include <CoreGraphics/CoreGraphics.h>
#include <stdbool.h>

/* Flags describing current state of the game */
#define CCWATCH_IN_MENU  0x01 /* A menu is open, so movement controls should be hidden */
#define CCWATCH_FLYING   0x02 /* Player is flying or noclipping */
#define CCWATCH_DELETING 0x04 /* Tapping deletes blocks, instead of placing them */
#define CCWATCH_LOADING  0x08 /* No world is loaded yet */
#define CCWATCH_SLOT_SHIFT 8  /* Index of the selected hotbar slot is stored in the upper bits */

/* Buttons shown by the native controls */
enum CCWatchButton {
	CCWATCH_BTN_UP,   /* Jump, or fly upwards */
	CCWATCH_BTN_DOWN, /* Fly downwards */
	CCWATCH_BTN_FLY,  /* Toggles flying */
	CCWATCH_BTN_MODE, /* Toggles between tapping placing and deleting blocks */
	CCWATCH_BTN_MENU  /* Opens or closes the pause menu */
};

/* NOTE: All of these callbacks are called on the engine's thread */
struct CCWatchCallbacks {
	/* Called when a frame has been rendered. (image is only valid during the callback) */
	void (*OnFrame)(CGImageRef image, int flags);
	/* Called when the game wants text to be entered */
	void (*OnOpenKeyboard)(const char* text, const char* placeholder);
	void (*OnCloseKeyboard)(void);
	/* Called to show a message. Engine is paused until CCWatch_DialogClosed is called */
	void (*OnDialog)(const char* title, const char* message);
	/* Called when the user has quit the game */
	void (*OnQuit)(void);
	/* Called when sounds are turned on or off */
	void (*OnAudioEnabled)(bool enabled);
	/* Called when music is about to be played, so should be downloaded if it hasn't been yet */
	void (*OnMusicNeeded)(void);
};

/* Starts the engine on a background thread */
/* dataDir is where maps/options are stored, texturePack and soundPack are paths to the bundled default assets */
void CCWatch_Start(const char* dataDir, const char* texturePack, const char* soundPack,
					int width, int height, int bottomInset, struct CCWatchCallbacks callbacks);
/* Starts playing again after OnQuit was called */
void CCWatch_Resume(void);

/* Touch input. (coordinates are in pixels) */
void CCWatch_TouchDown(int x, int y);
void CCWatch_TouchMove(int x, int y);
void CCWatch_TouchUp(int x, int y);
/* Movement stick. (both axes are from -1 to 1, positive is right/forwards) */
void CCWatch_SetStick(float turn, float walk);
void CCWatch_SetButton(enum CCWatchButton btn, bool pressed);
/* Digital crown, in number of steps turned */
void CCWatch_Scroll(int steps);

/* Text input */
void CCWatch_SubmitText(const char* text);
void CCWatch_CancelText(void);
void CCWatch_DialogClosed(void);

/* Called when app becomes active or inactive. The world is saved when inactive */
void CCWatch_SetActive(bool active);
/* Waits for the world to finish saving after app has become inactive */
bool CCWatch_WaitSaved(int timeoutMS);

/* Sound output */
#define CCWATCH_SAMPLE_RATE 44100
/* Retrieves the next samples to play. Returns false if they're all silent. (called on the audio thread) */
bool CCWatch_MixAudio(float* left, float* right, int count);
/* Called when the given number of songs have been downloaded so far */
void CCWatch_MusicProgress(int downloaded, int total);
/* Used by the audio backend to call the callbacks */
void Watch_SetAudioEnabled(bool enabled);
void Watch_RequestMusic(void);
#endif
