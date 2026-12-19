#include "window_callbacks.h"
#include "symbols.h"

#include <mcpelauncher/minecraft_version.h>
#include <game_window_manager.h>
#include <log.h>
#include <mcpelauncher/path_helper.h>
#include <cstdlib>
#include <string>
#include "settings.h"
#include "util.h"
#ifdef USE_IMGUI
#include "imgui_ui.h"
#endif

WindowCallbacks::WindowCallbacks(GameWindow& window, JniSupport& jniSupport, FakeInputQueue& inputQueue) : window(window), jniSupport(jniSupport), inputQueue(inputQueue) {
    useDirectMouseInput = Mouse::feed;
    useDirectKeyboardInput = (Keyboard::_states && (Keyboard::_inputs || Keyboard::_inputsLegacy) && Keyboard::_gameControllerId);
    if(Settings::fullscreen) {
        window.setFullscreen(true);
    }
    useRawInput = ReadEnvFlag("MCPELAUNCHER_CLIENT_RAW_INPUT");
    forcedMode = (InputMode)ReadEnvInt("MCPELAUNCHER_CLIENT_FORCED_INPUT_MODE", (int)forcedMode);
    inputModeSwitchDelay = ReadEnvInt("MCPELAUNCHER_CLIENT_INPUT_SWITCH_DELAY", inputModeSwitchDelay);
}

void WindowCallbacks::registerCallbacks() {
    using namespace std::placeholders;
    window.setWindowSizeCallback(std::bind(&WindowCallbacks::onWindowSizeCallback, this, _1, _2));
    window.setCloseCallback(std::bind(&WindowCallbacks::onClose, this));

    window.setMouseButtonCallback(std::bind(&WindowCallbacks::onMouseButton, this, _1, _2, _3, _4));
    window.setMousePositionCallback(std::bind(&WindowCallbacks::onMousePosition, this, _1, _2));
    window.setMouseRelativePositionCallback(std::bind(&WindowCallbacks::onMouseRelativePosition, this, _1, _2));
    window.setMouseScrollCallback(std::bind(&WindowCallbacks::onMouseScroll, this, _1, _2, _3, _4));
    window.setTouchStartCallback(std::bind(&WindowCallbacks::onTouchStart, this, _1, _2, _3));
    window.setTouchUpdateCallback(std::bind(&WindowCallbacks::onTouchUpdate, this, _1, _2, _3));
    window.setTouchEndCallback(std::bind(&WindowCallbacks::onTouchEnd, this, _1, _2, _3));
    window.setKeyboardCallback(std::bind(&WindowCallbacks::onKeyboard, this, _1, _2, _3));
    window.setKeyboardTextCallback(std::bind(&WindowCallbacks::onKeyboardText, this, _1));
    window.setDropCallback(std::bind(&WindowCallbacks::onDrop, this, _1));
    window.setPasteCallback(std::bind(&WindowCallbacks::onPaste, this, _1));
    window.setGamepadStateCallback(std::bind(&WindowCallbacks::onGamepadState, this, _1, _2));
    window.setGamepadButtonCallback(std::bind(&WindowCallbacks::onGamepadButton, this, _1, _2, _3));
    window.setGamepadAxisCallback(std::bind(&WindowCallbacks::onGamepadAxis, this, _1, _2, _3));
}

void WindowCallbacks::startSendEvents() {
    if(!sendEvents) {
        sendEvents = true;
        for(auto&& gp : gamepads) {
            jniSupport.setGameControllerConnected(gp.first, true);
        }
    }
    auto nextSize = Settings::menubarsize.load();
    if(nextSize != menubarsize) {
        menubarsize = nextSize;
        int w, h;
        window.getWindowSize(w, h);
        onWindowSizeCallback(w, h);
    }
    if(delayedPaste > 0) {
        delayedPaste--;
        if(delayedPaste == 0) {
            jniSupport.getTextInputHandler().onTextInput("\x08");
            jniSupport.getTextInputHandler().onTextInput(lastPasteStr);
        }
    }
}

void WindowCallbacks::onWindowSizeCallback(int w, int h) {
    jniSupport.onWindowResized(w, h - menubarsize);
}

void WindowCallbacks::setCursorLocked(bool locked) {
    cursorLocked = locked;
    if(hasInputMode(InputMode::Mouse, false))
        window.setCursorDisabled(locked);
}

void WindowCallbacks::onClose() {
    _Exit(0);
}

void WindowCallbacks::setFullscreen(bool isFs) {
    if(Settings::fullscreen != isFs) {
        window.setFullscreen(isFs);
        Settings::fullscreen = isFs;
        Settings::save();
    }
}

WindowCallbacks::InputMode WindowCallbacks::getInputMode() {
    return inputMode;
}

bool WindowCallbacks::hasInputMode(WindowCallbacks::InputMode want, bool changeMode) {
    if(!sendEvents) {
        return false;
    }
    if(useRawInput) {
        return true;
    }
    if(forcedMode != InputMode::Unknown) {
        return want == forcedMode;
    }
    auto now = std::chrono::high_resolution_clock::now();
    if(inputMode == want || (changeMode && ((int)want < (int)inputMode || (now - lastUpdated) > std::chrono::milliseconds(inputModeSwitchDelay)))) {
        if(inputMode != want) {
#ifndef NDEBUG
            printf("Input Mode changed to %d\n", (int)want);
#endif
            if(want == InputMode::Mouse) {
                window.setCursorDisabled(cursorLocked);
            } else {
                window.setCursorDisabled(true);
            }
        }
        inputMode = want;
        lastUpdated = now;
        return true;
    }
    return false;
}

void WindowCallbacks::onMouseButton(double x, double y, int btn, MouseButtonAction action) {
    if(hasInputMode(InputMode::Mouse)) {
        if(mouseButtonCallbacksLock.try_lock()) {
            for(size_t i = 0; i < mouseButtonCallbacks.size(); i++) {
                if(mouseButtonCallbacks[i].callback(mouseButtonCallbacks[i].user, x, y, (int)btn, (int)action)) {
                    mouseButtonCallbacksLock.unlock();
                    return;
                }
            }
            mouseButtonCallbacksLock.unlock();
        }
        if(btn < 1)
            return;
#ifdef USE_IMGUI
        if(btn >= 1 && btn <= 3) {
            // Update shared input state for ImGui
            if(btn - 1 < 5) {
                sharedInputState.mouseDown[btn - 1] = (action != MouseButtonAction::RELEASE);
            }

            // Check if ImGui wants to capture this input
            if(sharedInputState.wantCaptureMouse.load() && !window.getCursorDisabled()) {
                return;
            }
        }
#endif
        if(options.emulateTouch) {
            if(jniSupport.isGameActivityVersion()) {
                sendEmulatedTouchEvent(0, action == MouseButtonAction::PRESS ? AMOTION_EVENT_ACTION_DOWN : AMOTION_EVENT_ACTION_UP, x, y - menubarsize);
            } else {
                inputQueue.addEvent(FakeMotionEvent(AINPUT_SOURCE_TOUCHSCREEN, action == MouseButtonAction::PRESS ? AMOTION_EVENT_ACTION_DOWN : AMOTION_EVENT_ACTION_UP, 0, x, y - menubarsize));
            }
            return;
        }
        if(btn > 3) {
            // Seems to get recognized same as regular Mousebuttons as Button4 or higher, but ignored from mouse
            return onKeyboard((KeyCode)btn, action == MouseButtonAction::PRESS ? KeyAction::PRESS : KeyAction::RELEASE, 0);
        }
        if(useDirectMouseInput)
            Mouse::feed((char)btn, (char)(action == MouseButtonAction::PRESS ? 1 : 0), (short)x, (short)(y - menubarsize), 0, 0);
        else if(!jniSupport.isGameActivityVersion()) {
            if(action == MouseButtonAction::PRESS) {
                buttonState |= mapMouseButtonToAndroid(btn);
                inputQueue.addEvent(FakeMotionEvent(AINPUT_SOURCE_MOUSE, AMOTION_EVENT_ACTION_BUTTON_PRESS, 0, x, y - menubarsize, buttonState, 0));
            } else if(action == MouseButtonAction::RELEASE) {
                buttonState = buttonState & ~mapMouseButtonToAndroid(btn);
                inputQueue.addEvent(FakeMotionEvent(AINPUT_SOURCE_MOUSE, AMOTION_EVENT_ACTION_BUTTON_RELEASE, 0, x, y - menubarsize, buttonState, 0));
            }
        } else {
            if(action == MouseButtonAction::PRESS) {
                buttonState |= mapMouseButtonToAndroid(btn);
            } else {
                buttonState = buttonState & ~mapMouseButtonToAndroid(btn);
            }
            sendMouseEvent(AINPUT_SOURCE_MOUSE, 0, (action == MouseButtonAction::PRESS) ? AMOTION_EVENT_ACTION_BUTTON_PRESS : AMOTION_EVENT_ACTION_BUTTON_RELEASE, buttonState, x, y - menubarsize, 0);
        }
    }
}
void WindowCallbacks::onMousePosition(double x, double y) {
    if(hasInputMode(InputMode::Mouse)) {
        if(mousePositionCallbacksLock.try_lock()) {
            for(size_t i = 0; i < mousePositionCallbacks.size(); i++) {
                if(mousePositionCallbacks[i].callback(mousePositionCallbacks[i].user, x, y, false)) {
                    mousePositionCallbacksLock.unlock();
                    return;
                }
            }
            mousePositionCallbacksLock.unlock();
        }
#ifdef USE_IMGUI
        // Update shared input state for ImGui
        sharedInputState.mousePosX = x;
        sharedInputState.mousePosY = y;

        // Check if ImGui wants to capture this input
        if(sharedInputState.wantCaptureMouse.load() && !window.getCursorDisabled()) {
            return;
        }
#endif
        if(options.emulateTouch) {
            if(jniSupport.isGameActivityVersion()) {
                sendEmulatedTouchEvent(0, AMOTION_EVENT_ACTION_MOVE, x, y - menubarsize);
            } else {
                inputQueue.addEvent(FakeMotionEvent(AINPUT_SOURCE_TOUCHSCREEN, AMOTION_EVENT_ACTION_MOVE, 0, x, y - menubarsize));
            }
            return;
        }
        if(useDirectMouseInput)
            Mouse::feed(0, 0, (short)x, (short)(y - menubarsize), 0, 0);
        else if(jniSupport.isGameActivityVersion()) {
            sendMouseEvent(AINPUT_SOURCE_MOUSE, 0, AMOTION_EVENT_ACTION_HOVER_MOVE, buttonState, x, y - menubarsize, 0);
        } else
            inputQueue.addEvent(FakeMotionEvent(AINPUT_SOURCE_MOUSE, AMOTION_EVENT_ACTION_HOVER_MOVE, 0, x, y - menubarsize, buttonState, 0));
    }
}
void WindowCallbacks::onMouseRelativePosition(double x, double y) {
    if(hasInputMode(InputMode::Mouse, std::abs(x) > 10 || std::abs(y) > 10)) {
        if(mousePositionCallbacksLock.try_lock()) {
            for(size_t i = 0; i < mousePositionCallbacks.size(); i++) {
                if(mousePositionCallbacks[i].callback(mousePositionCallbacks[i].user, x, y, true)) {
                    mousePositionCallbacksLock.unlock();
                    return;
                }
            }
            mousePositionCallbacksLock.unlock();
        }
        if(useDirectMouseInput)
            Mouse::feed(0, 0, 0, 0, (short)x, (short)y);
        else if(jniSupport.isGameActivityVersion()) {
            GameActivityMotionEvent event = {};
            sendMouseEvent(AINPUT_SOURCE_MOUSE_RELATIVE, 0, AMOTION_EVENT_ACTION_HOVER_MOVE, buttonState, x, y, 0);
        } else
            inputQueue.addEvent(FakeMotionEvent(AINPUT_SOURCE_MOUSE_RELATIVE, AMOTION_EVENT_ACTION_HOVER_MOVE, 0, x, y, buttonState, 0));
    }
}
void WindowCallbacks::onMouseScroll(double x, double y, double dx, double dy) {
    if(hasInputMode(InputMode::Mouse)) {
        if(mouseScrollCallbacksLock.try_lock()) {
            for(size_t i = 0; i < mouseScrollCallbacks.size(); i++) {
                if(mouseScrollCallbacks[i].callback(mouseScrollCallbacks[i].user, x, y, dx, dy)) {
                    mouseScrollCallbacksLock.unlock();
                    return;
                }
            }
            mouseScrollCallbacksLock.unlock();
        }
#ifdef USE_IMGUI
        // Update shared input state for ImGui
        sharedInputState.mouseWheelDX = dx;
        sharedInputState.mouseWheelDY = dy;
        sharedInputState.mouseWheelUpdated = true;

        // Check if ImGui wants to capture this input
        if(sharedInputState.wantCaptureMouse.load() && !window.getCursorDisabled()) {
            return;
        }
#endif
#ifdef __APPLE__
        signed char cdy = (signed char)std::max(std::min((dx + dy) * 127.0, 127.0), -127.0);
#else
        signed char cdy = (signed char)std::max(std::min(dy * 127.0, 127.0), -127.0);
#endif
        if(useDirectMouseInput)
            Mouse::feed(4, (char&)cdy, 0, 0, (short)x, (short)y - menubarsize);
        else if(jniSupport.isGameActivityVersion()) {
            if(std::abs(cdy + scrollDeltaCache) < 32) {
                scrollDeltaCache += cdy;
                return;
            }
            scrollDeltaCache = 0;
            cdy = std::signbit(cdy) ? -1 : 1;
            sendMouseEvent(AINPUT_SOURCE_MOUSE, 0, AMOTION_EVENT_ACTION_SCROLL, buttonState, x, y - menubarsize, cdy);
        }
        else
            inputQueue.addEvent(FakeMotionEvent(AINPUT_SOURCE_MOUSE, AMOTION_EVENT_ACTION_SCROLL, 0, x, y - menubarsize, buttonState, cdy));
    }
}

void WindowCallbacks::sendMouseEvent(int32_t source, int32_t deviceId, int32_t action, int32_t buttonState, float x, float y, float scrollY) {
    GameActivityMotionEvent event = {};
    event.source = source;
    event.deviceId = deviceId;
    event.action = action;
    event.buttonState = buttonState;
    event.precisionX = x;
    event.precisionY = y;
    event.pointerCount = 2;
    event.pointers[0].axisValues[AMOTION_EVENT_AXIS_X] = x;
    event.pointers[0].axisValues[AMOTION_EVENT_AXIS_Y] = y;
    event.pointers[0].rawX = x;
    event.pointers[0].rawY = x;
    event.pointers[0].axisValues[AMOTION_EVENT_AXIS_VSCROLL] = scrollY;

    jniSupport.sendMotionEvent(&event);
}

static int64_t touchUptimeMillis() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

size_t WindowCallbacks::findTouchPointer(int sourceId) {
    for(size_t i = 0; i < touchPointers.size(); i++) {
        if(touchPointers[i].sourceId == sourceId) {
            return i;
        }
    }
    return touchPointers.size();
}

void WindowCallbacks::onTouchStart(int id, double x, double y) {
    if(!hasInputMode(InputMode::Touch)) {
        return;
    }
#ifdef USE_IMGUI
    if(imGuiTouchId == -1) {
        imGuiTouchId = id;
        sharedInputState.touchPosX = x;
        sharedInputState.touchPosY = y;
        sharedInputState.touchDown = true;
        sharedInputState.touchId = id;
        sharedInputState.touchUpdated = true;
        imGuiTouchCaptured = sharedInputState.wantCaptureMouse.load() || y < menubarsize;
        if(imGuiTouchCaptured) {
            return;
        }
    }
#endif
    pointerDown(id, (float)x, (float)(y - menubarsize));
}

void WindowCallbacks::pointerDown(int sourceId, float gameX, float gameY) {
    size_t index = findTouchPointer(sourceId);
    if(index < touchPointers.size()) {
        touchPointers[index].x = gameX;
        touchPointers[index].y = gameY;
        sendTouchEvent(AMOTION_EVENT_ACTION_MOVE, index, sourceId);
        return;
    }
    if(touchPointers.size() >= GAMEACTIVITY_MAX_NUM_POINTERS_IN_MOTION_EVENT) {
        return;
    }
    index = 0;
    while(index < touchPointers.size() && touchPointers[index].id == (int32_t)index) {
        index++;
    }
    touchPointers.insert(touchPointers.begin() + index, TouchPointer{sourceId, (int32_t)index, gameX, gameY});
    if(touchPointers.size() == 1) {
        touchDownTime = touchUptimeMillis();
        sendTouchEvent(AMOTION_EVENT_ACTION_DOWN, index, sourceId);
    } else {
        sendTouchEvent(AMOTION_EVENT_ACTION_POINTER_DOWN, index, sourceId);
    }
}

void WindowCallbacks::onTouchUpdate(int id, double x, double y) {
    if(!hasInputMode(InputMode::Touch)) {
        return;
    }
#ifdef USE_IMGUI
    if(imGuiTouchId == id) {
        sharedInputState.touchPosX = x;
        sharedInputState.touchPosY = y;
        sharedInputState.touchUpdated = true;
        if(imGuiTouchCaptured) {
            return;
        }
    }
#endif
    pointerMove(id, (float)x, (float)(y - menubarsize));
}

void WindowCallbacks::pointerMove(int sourceId, float gameX, float gameY) {
    size_t index = findTouchPointer(sourceId);
    if(index == touchPointers.size()) {
        return;
    }
    if(touchPointers[index].x == gameX && touchPointers[index].y == gameY) {
        return;
    }
    touchPointers[index].x = gameX;
    touchPointers[index].y = gameY;
    sendTouchEvent(AMOTION_EVENT_ACTION_MOVE, index, sourceId);
}

void WindowCallbacks::onTouchEnd(int id, double x, double y) {
    if(!hasInputMode(InputMode::Touch)) {
        return;
    }
#ifdef USE_IMGUI
    if(imGuiTouchId == id) {
        sharedInputState.touchPosX = x;
        sharedInputState.touchPosY = y;
        sharedInputState.touchDown = false;
        sharedInputState.touchId = -1;
        sharedInputState.touchUpdated = true;
        imGuiTouchId = -1;
        if(imGuiTouchCaptured) {
            imGuiTouchCaptured = false;
            return;
        }
    }
#endif
    pointerUp(id, (float)x, (float)(y - menubarsize));
}

void WindowCallbacks::pointerUp(int sourceId, float gameX, float gameY) {
    size_t index = findTouchPointer(sourceId);
    if(index == touchPointers.size()) {
        return;
    }
    touchPointers[index].x = gameX;
    touchPointers[index].y = gameY;
    sendTouchEvent(touchPointers.size() == 1 ? AMOTION_EVENT_ACTION_UP : AMOTION_EVENT_ACTION_POINTER_UP, index, sourceId);
    touchPointers.erase(touchPointers.begin() + index);
}

void WindowCallbacks::sendTouchEvent(int32_t action, size_t index, int sourceId) {
    if(jniSupport.isGameActivityVersion()) {
        GameActivityMotionEvent ev = {};
        ev.source = AINPUT_SOURCE_TOUCHSCREEN;
        ev.action = action;
        if(action == AMOTION_EVENT_ACTION_POINTER_DOWN || action == AMOTION_EVENT_ACTION_POINTER_UP) {
            ev.action |= (int32_t)(index << AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT);
        }
        ev.eventTime = touchUptimeMillis();
        ev.downTime = touchDownTime;
        ev.precisionX = 1;
        ev.precisionY = 1;
        ev.pointerCount = (uint32_t)touchPointers.size();
        for(size_t i = 0; i < touchPointers.size(); i++) {
            GameActivityPointerAxes &pointer = ev.pointers[i];
            pointer.id = touchPointers[i].id;
            pointer.toolType = AMOTION_EVENT_TOOL_TYPE_FINGER;
            pointer.axisValues[AMOTION_EVENT_AXIS_X] = touchPointers[i].x;
            pointer.axisValues[AMOTION_EVENT_AXIS_Y] = touchPointers[i].y;
            pointer.axisValues[AMOTION_EVENT_AXIS_PRESSURE] = 1;
            pointer.rawX = touchPointers[i].x;
            pointer.rawY = touchPointers[i].y;
        }
        jniSupport.sendMotionEvent(&ev);
    } else {
        int32_t legacyAction = action;
        if(action == AMOTION_EVENT_ACTION_POINTER_DOWN) {
            legacyAction = AMOTION_EVENT_ACTION_DOWN;
        } else if(action == AMOTION_EVENT_ACTION_POINTER_UP) {
            legacyAction = AMOTION_EVENT_ACTION_UP;
        }
        const TouchPointer &pointer = touchPointers[index];
        inputQueue.addEvent(FakeMotionEvent(AINPUT_SOURCE_TOUCHSCREEN, legacyAction, pointer.id, pointer.x, pointer.y));
    }
}

void WindowCallbacks::sendEmulatedTouchEvent(int32_t pointerId, int32_t action, float x, float y) {
    GameActivityMotionEvent ev = {};
    ev.source = AINPUT_SOURCE_TOUCHSCREEN;
    ev.action = action;
    ev.pointerCount = 1;
    ev.deviceId = 0;
    ev.pointers[0].id = pointerId;
    ev.pointers[0].axisValues[AMOTION_EVENT_AXIS_X] = x;
    ev.pointers[0].axisValues[AMOTION_EVENT_AXIS_Y] = y;
    ev.pointers[0].rawX = x;
    ev.pointers[0].rawY = y;
    jniSupport.sendMotionEvent(&ev);
}

static bool deadKey(KeyCode key) {
    switch(WindowCallbacks::mapMinecraftToAndroidKey(key)) {
    case AKEYCODE_DEL:
    case AKEYCODE_FORWARD_DEL:
    case AKEYCODE_SHIFT_LEFT:
    case AKEYCODE_SHIFT_RIGHT:
    case AKEYCODE_ALT_LEFT:
    case AKEYCODE_ALT_RIGHT:
    case AKEYCODE_CTRL_LEFT:
    case AKEYCODE_CTRL_RIGHT:
    case AKEYCODE_CAPS_LOCK:
    case AKEYCODE_META_LEFT:
    case AKEYCODE_META_RIGHT:
    case AKEYCODE_ESCAPE:
    case AKEYCODE_ENTER:
    case AKEYCODE_VOLUME_UP:
    case AKEYCODE_VOLUME_DOWN:
    case AKEYCODE_VOLUME_MUTE:
    case AKEYCODE_DPAD_LEFT:
    case AKEYCODE_DPAD_RIGHT:
    case AKEYCODE_DPAD_UP:
    case AKEYCODE_DPAD_UP_LEFT:
    case AKEYCODE_DPAD_UP_RIGHT:
    case AKEYCODE_DPAD_DOWN:
    case AKEYCODE_DPAD_DOWN_LEFT:
    case AKEYCODE_DPAD_DOWN_RIGHT:
    case AKEYCODE_UNKNOWN:
        return true;
    }
    return false;
}

void WindowCallbacks::onKeyboard(KeyCode key, KeyAction action, int mods) {
    if(hasInputMode(InputMode::Mouse)) {
        if(keyboardCallbacksLock.try_lock()) {
            for(size_t i = 0; i < keyboardCallbacks.size(); i++) {
                if(keyboardCallbacks[i].callback(keyboardCallbacks[i].user, (int)key, (int)action)) {
                    keyboardCallbacksLock.unlock();
                    return;
                }
            }
            keyboardCallbacksLock.unlock();
        }
#ifdef USE_IMGUI
        // Update shared input state for ImGui
        if((int)key < 512) {
            sharedInputState.keyDown[(int)key] = (action != KeyAction::RELEASE);
        }

        // Check if ImGui wants to capture this input
        if(sharedInputState.wantCaptureKeyboard.load() || sharedInputState.wantTextInput.load()) {
            return;
        }
#endif
// return onKeyboard((KeyCode) 4, KeyAction::PRESS);
// key = (KeyCode) 0x21;
#ifdef __APPLE__
        int modCTRL = mods & KEY_MOD_SUPER;
#else
        int modCTRL = mods & KEY_MOD_CTRL;
#endif

        if(modCTRL && action == KeyAction::PRESS && key == KeyCode::C && jniSupport.getTextInputHandler().getCopyText() != "") {
            window.setClipboardText(jniSupport.getTextInputHandler().getCopyText());
        } else {
            jniSupport.getTextInputHandler().onKeyPressed(key, action, mods);
        }

        if(key == KeyCode::FN11 && action == KeyAction::PRESS)
            setFullscreen(!Settings::fullscreen);

        if(useDirectKeyboardInput && (action == KeyAction::PRESS || action == KeyAction::RELEASE)) {
            if(Keyboard::useLegacyKeyboard) {
                Keyboard::LegacyInputEvent evData{};
                evData.key = (unsigned int)key & 0xff;
                evData.event = (action == KeyAction::PRESS ? 1 : 0);
                evData.controllerId = *Keyboard::_gameControllerId;
                Keyboard::_inputsLegacy->push_back(evData);
                Keyboard::_states[(int)key & 0xff] = evData.event;
            } else {
                Keyboard::InputEvent evData{};
                evData.modShift = Keyboard::_states[16];
                evData.modCtrl = Keyboard::_states[17];
                evData.modAlt = Keyboard::_states[18];
                evData.key = (unsigned int)key & 0xff;
                evData.event = (action == KeyAction::PRESS ? 1 : 0);
                evData.controllerId = *Keyboard::_gameControllerId;
                Keyboard::_inputs->push_back(evData);
                Keyboard::_states[(int)key & 0xff] = evData.event;
            }
            return;
        }

        int32_t state = 0;

        if(mods & KEY_MOD_SHIFT) {
            state |= AMETA_SHIFT_ON;
        }
        if(mods & KEY_MOD_ALT) {
            state |= AMETA_ALT_ON;
        }
        if(mods & KEY_MOD_CTRL) {
            state |= AMETA_CTRL_ON;
        }
        if(mods & KEY_MOD_SUPER) {
            state |= AMETA_META_ON;
        }
        if(mods & KEY_MOD_CAPSLOCK) {
            state |= AMETA_CAPS_LOCK_ON;
        }
        if(mods & KEY_MOD_NUMLOCK) {
            state |= AMETA_NUM_LOCK_ON;
        }

        if(jniSupport.isGameActivityVersion()) {
            GameActivityKeyEvent event = {};
            event.deviceId = 0;
            event.source = AINPUT_SOURCE_KEYBOARD;
            event.action = (action == KeyAction::PRESS) ? AKEY_EVENT_ACTION_DOWN : AKEY_EVENT_ACTION_UP;
            event.metaState = state;
            event.keyCode = mapMinecraftToAndroidKey(key);
            if(action == KeyAction::PRESS)
                jniSupport.sendKeyDown(&event);
            else if(action == KeyAction::RELEASE)
                jniSupport.sendKeyUp(&event);
        } else {
            if(action == KeyAction::PRESS)
                inputQueue.addEvent(FakeKeyEvent(AKEY_EVENT_ACTION_DOWN, mapMinecraftToAndroidKey(key), state));
            else if(action == KeyAction::RELEASE)
                inputQueue.addEvent(FakeKeyEvent(AKEY_EVENT_ACTION_UP, mapMinecraftToAndroidKey(key), state));
        }
    }
}
void WindowCallbacks::onKeyboardText(std::string const& c) {
#ifdef USE_IMGUI
    // Add text input to shared state
    {
        std::lock_guard<std::mutex> lock(sharedInputState.textInputMutex);
        sharedInputState.textInputBuffer += c;
        sharedInputState.textInputUpdated = true;
    }

    // Check if ImGui wants to capture this input
    if(sharedInputState.wantCaptureKeyboard.load()) {
        return;
    }
#endif
    if(c == "\n" && !jniSupport.getTextInputHandler().isMultiline())
        jniSupport.onReturnKeyPressed();
    else
        jniSupport.getTextInputHandler().onTextInput(c);
}
void WindowCallbacks::onDrop(std::string const& path) {
    jniSupport.importFile(path);
}
void WindowCallbacks::onPaste(std::string const& str) {
#ifdef USE_IMGUI
    Settings::clipboard = str;
#endif
    if(Settings::enable_keyboard_autofocus_paste_patches_1_20_60) {
        lastPasteStr = str;
    }
    jniSupport.getTextInputHandler().onTextInput(str);
}
void WindowCallbacks::onGamepadState(int gamepad, bool connected) {
    Log::trace("WindowCallbacks", "Gamepad %s #%i", connected ? "connected" : "disconnected", gamepad);
    if(connected)
        gamepads.insert({gamepad, GamepadData()});
    else
        gamepads.erase(gamepad);

    if(sendEvents) {
        // This crashs the game 1.16.210+ during init, but works after loading
        // We block sendEvents before the game starts polling the looper, to avoid the crash
        // 1.19.60+ requires calling this method, otherwise the game ignores the gamepad input
        jniSupport.setGameControllerConnected(gamepad, connected);
    }
}

void WindowCallbacks::queueGamepadAxisInputIfNeeded(int gamepad) {
    if(!needsQueueGamepadInput && !jniSupport.isGameActivityVersion())
        return;
    if(jniSupport.isGameActivityVersion()) {
        auto gpi = gamepads.find(gamepad);
        if(gpi == gamepads.end())
            return;
        auto& gp = gpi->second;

        GameActivityMotionEvent ev = {};
        ev.source = AINPUT_SOURCE_GAMEPAD;
        ev.deviceId = gamepad;
        ev.action = AMOTION_EVENT_ACTION_MOVE;
        ev.pointerCount = 1;
        ev.pointers[0].id = 0;
        ev.pointers[0].axisValues[AMOTION_EVENT_AXIS_X] = gp.axis[(int)GamepadAxisId::LEFT_X];
        ev.pointers[0].axisValues[AMOTION_EVENT_AXIS_Y] = gp.axis[(int)GamepadAxisId::LEFT_Y];
        ev.pointers[0].axisValues[AMOTION_EVENT_AXIS_RX] = gp.axis[(int)GamepadAxisId::RIGHT_X];
        ev.pointers[0].axisValues[AMOTION_EVENT_AXIS_RY] = gp.axis[(int)GamepadAxisId::RIGHT_Y];
        ev.pointers[0].axisValues[AMOTION_EVENT_AXIS_BRAKE] = gp.axis[(int)GamepadAxisId::LEFT_TRIGGER];
        ev.pointers[0].axisValues[AMOTION_EVENT_AXIS_GAS] = gp.axis[(int)GamepadAxisId::RIGHT_TRIGGER];

        float hatX = 0;
        if(gp.button[(int)GamepadButtonId::DPAD_LEFT])
            hatX = -1.f;
        if(gp.button[(int)GamepadButtonId::DPAD_RIGHT])
            hatX = 1.f;
        ev.pointers[0].axisValues[AMOTION_EVENT_AXIS_HAT_X] = hatX;

        float hatY = 0;
        if(gp.button[(int)GamepadButtonId::DPAD_UP])
            hatY = -1.f;
        if(gp.button[(int)GamepadButtonId::DPAD_DOWN])
            hatY = 1.f;
        ev.pointers[0].axisValues[AMOTION_EVENT_AXIS_HAT_Y] = hatY;

        jniSupport.sendMotionEvent(&ev);
    } else {
        inputQueue.addEvent(FakeMotionEvent(AINPUT_SOURCE_GAMEPAD, gamepad, AMOTION_EVENT_ACTION_MOVE, 0, 0.f, 0.f,
                                            [this, gamepad](int axis) {
                                                auto gpi = gamepads.find(gamepad);
                                                if(gpi == gamepads.end())
                                                    return 0.f;
                                                auto& gp = gpi->second;
                                                if(axis == AMOTION_EVENT_AXIS_X)
                                                    return gp.axis[(int)GamepadAxisId::LEFT_X];
                                                if(axis == AMOTION_EVENT_AXIS_Y)
                                                    return gp.axis[(int)GamepadAxisId::LEFT_Y];
                                                if(axis == AMOTION_EVENT_AXIS_RX)
                                                    return gp.axis[(int)GamepadAxisId::RIGHT_X];
                                                if(axis == AMOTION_EVENT_AXIS_RY)
                                                    return gp.axis[(int)GamepadAxisId::RIGHT_Y];
                                                if(axis == AMOTION_EVENT_AXIS_BRAKE)
                                                    return gp.axis[(int)GamepadAxisId::LEFT_TRIGGER];
                                                if(axis == AMOTION_EVENT_AXIS_GAS)
                                                    return gp.axis[(int)GamepadAxisId::RIGHT_TRIGGER];
                                                if(axis == AMOTION_EVENT_AXIS_HAT_X) {
                                                    if(gp.button[(int)GamepadButtonId::DPAD_LEFT])
                                                        return -1.f;
                                                    if(gp.button[(int)GamepadButtonId::DPAD_RIGHT])
                                                        return 1.f;
                                                    return 0.f;
                                                }
                                                if(axis == AMOTION_EVENT_AXIS_HAT_Y) {
                                                    if(gp.button[(int)GamepadButtonId::DPAD_UP])
                                                        return -1.f;
                                                    if(gp.button[(int)GamepadButtonId::DPAD_DOWN])
                                                        return 1.f;
                                                    return 0.f;
                                                }
                                                return 0.f;
                                            }));
    }
    needsQueueGamepadInput = false;
}

void WindowCallbacks::onGamepadButton(int gamepad, GamepadButtonId btn, bool pressed) {
    if(hasInputMode(InputMode::Gamepad)) {
        auto gpi = gamepads.find(gamepad);
        if(gpi == gamepads.end())
            return;
        auto& gp = gpi->second;
        if((int)btn < 0 || (int)btn >= 15)
            throw std::runtime_error("bad button id");
        if(gp.button[(int)btn] == pressed)
            return;
        gp.button[(int)btn] = pressed;

        if(btn == GamepadButtonId::DPAD_UP || btn == GamepadButtonId::DPAD_DOWN || btn == GamepadButtonId::DPAD_LEFT || btn == GamepadButtonId::DPAD_RIGHT) {
            queueGamepadAxisInputIfNeeded(gamepad);
            return;
        }

        if(jniSupport.isGameActivityVersion()) {
            GameActivityKeyEvent event = {};
            event.deviceId = gamepad;
            event.source = AINPUT_SOURCE_GAMEPAD;
            event.action = pressed ? AKEY_EVENT_ACTION_DOWN : AKEY_EVENT_ACTION_UP;
            event.keyCode = mapGamepadToAndroidKey(btn);
            if(pressed)
                jniSupport.sendKeyDown(&event);
            else
                jniSupport.sendKeyUp(&event);
        } else {
            if(pressed)
                inputQueue.addEvent(FakeKeyEvent(AINPUT_SOURCE_GAMEPAD, gamepad, AKEY_EVENT_ACTION_DOWN, mapGamepadToAndroidKey(btn)));
            else
                inputQueue.addEvent(FakeKeyEvent(AINPUT_SOURCE_GAMEPAD, gamepad, AKEY_EVENT_ACTION_UP, mapGamepadToAndroidKey(btn)));
        }
    }
}

void WindowCallbacks::onGamepadAxis(int gamepad, GamepadAxisId ax, float value) {
    if(hasInputMode(InputMode::Gamepad, std::abs(value) > 0.4f)) {
        auto gpi = gamepads.find(gamepad);
        if(gpi == gamepads.end())
            return;
        auto& gp = gpi->second;
        if((int)ax < 0 || (int)ax >= 6)
            throw std::runtime_error("bad axis id");
        gp.axis[(int)ax] = value;
        queueGamepadAxisInputIfNeeded(gamepad);
    }
}

void WindowCallbacks::addKeyboardCallback(void* user, bool (*callback)(void* user, int keyCode, int action)) {
    keyboardCallbacksLock.lock();
    keyboardCallbacks.emplace_back(KeyboardInputCallback{.user = user, .callback = callback});
    keyboardCallbacksLock.unlock();
}

void WindowCallbacks::addMouseButtonCallback(void* user, bool (*callback)(void* user, double x, double y, int button, int action)) {
    mouseButtonCallbacksLock.lock();
    mouseButtonCallbacks.emplace_back(MouseButtonCallback{.user = user, .callback = callback});
    mouseButtonCallbacksLock.unlock();
}

void WindowCallbacks::addMousePositionCallback(void* user, bool (*callback)(void* user, double x, double y, bool relative)) {
    mousePositionCallbacksLock.lock();
    mousePositionCallbacks.emplace_back(MousePositionCallback{.user = user, .callback = callback});
    mousePositionCallbacksLock.unlock();
}

void WindowCallbacks::addMouseScrollCallback(void* user, bool (*callback)(void* user, double x, double y, double dx, double dy)) {
    mouseScrollCallbacksLock.lock();
    mouseScrollCallbacks.emplace_back(MouseScrollCallback{.user = user, .callback = callback});
    mouseScrollCallbacksLock.unlock();
}

void WindowCallbacks::setDelayedPaste() {
    delayedPaste = 2;
}

void WindowCallbacks::loadGamepadMappings() {
    auto windowManager = GameWindowManager::getManager();
    std::vector<std::string> controllerDbPaths;
    PathHelper::findAllDataFiles("gamecontrollerdb.txt", [&controllerDbPaths](std::string const& path) {
        controllerDbPaths.push_back(path);
    });
    // Bugfix: allow users to change internal gamepad layouts
    std::reverse(controllerDbPaths.begin(), controllerDbPaths.end());
    for(std::string const& path : controllerDbPaths) {
        Log::trace("Launcher", "Loading gamepad mappings: %s", path.c_str());
        windowManager->addGamepadMappingFile(path);
    }
}

WindowCallbacks::GamepadData::GamepadData() {
    for(int i = 0; i < 6; i++)
        axis[i] = 0.f;
    memset(button, 0, sizeof(button));
}

int WindowCallbacks::mapMouseButtonToAndroid(int btn) {
    switch(btn) {
    case 1:
        return AMOTION_EVENT_BUTTON_PRIMARY;
    case 2:
        return AMOTION_EVENT_BUTTON_SECONDARY;
    case 3:
        return AMOTION_EVENT_BUTTON_TERTIARY;
    case 8:
        return AMOTION_EVENT_BUTTON_BACK;
    case 9:
        return AMOTION_EVENT_BUTTON_FORWARD;
    }
    return btn;
}

int WindowCallbacks::mapMinecraftToAndroidKey(KeyCode code) {
    if(code >= KeyCode::NUM_0 && code <= KeyCode::NUM_9)
        return (int)code - (int)KeyCode::NUM_0 + AKEYCODE_0;
    if(code >= KeyCode::NUMPAD_0 && code <= KeyCode::NUMPAD_9)
        return (int)code - (int)KeyCode::NUMPAD_0 + AKEYCODE_NUMPAD_0;
    if(code >= KeyCode::A && code <= KeyCode::Z)
        return (int)code - (int)KeyCode::A + AKEYCODE_A;
    if(code >= KeyCode::FN1 && code <= KeyCode::FN12)
        return (int)code - (int)KeyCode::FN1 + AKEYCODE_F1;
    switch(code) {
    case KeyCode::BACK:
        return AKEYCODE_BACK;
    case KeyCode::BACKSPACE:
        return AKEYCODE_DEL;
    case KeyCode::TAB:
        return AKEYCODE_TAB;
    case KeyCode::ENTER:
        return AKEYCODE_ENTER;
    case KeyCode::LEFT_SHIFT:
        return AKEYCODE_SHIFT_LEFT;
    case KeyCode::RIGHT_SHIFT:
        return AKEYCODE_SHIFT_RIGHT;
    case KeyCode::LEFT_CTRL:
        return AKEYCODE_CTRL_LEFT;
    case KeyCode::RIGHT_CTRL:
        return AKEYCODE_CTRL_RIGHT;
    case KeyCode::PAUSE:
        return AKEYCODE_BREAK;
    case KeyCode::CAPS_LOCK:
        return AKEYCODE_CAPS_LOCK;
    case KeyCode::ESCAPE:
        return AKEYCODE_ESCAPE;
    case KeyCode::SPACE:
        return AKEYCODE_SPACE;
    case KeyCode::PAGE_UP:
        return AKEYCODE_PAGE_UP;
    case KeyCode::PAGE_DOWN:
        return AKEYCODE_PAGE_DOWN;
    case KeyCode::END:
        return AKEYCODE_MOVE_END;
    case KeyCode::HOME:
        return AKEYCODE_MOVE_HOME;
    case KeyCode::LEFT:
        return AKEYCODE_DPAD_LEFT;
    case KeyCode::UP:
        return AKEYCODE_DPAD_UP;
    case KeyCode::RIGHT:
        return AKEYCODE_DPAD_RIGHT;
    case KeyCode::DOWN:
        return AKEYCODE_DPAD_DOWN;
    case KeyCode::INSERT:
        return AKEYCODE_INSERT;
    case KeyCode::DELETE:
        return AKEYCODE_FORWARD_DEL;
    case KeyCode::NUM_LOCK:
        return AKEYCODE_NUM_LOCK;
    case KeyCode::SCROLL_LOCK:
        return AKEYCODE_SCROLL_LOCK;
    case KeyCode::SEMICOLON:
        return AKEYCODE_SEMICOLON;
    case KeyCode::EQUAL:
        return AKEYCODE_EQUALS;
    case KeyCode::COMMA:
        return AKEYCODE_COMMA;
    case KeyCode::MINUS:
        return AKEYCODE_MINUS;
    case KeyCode::NUMPAD_ADD:
        return AKEYCODE_NUMPAD_ADD;
    case KeyCode::NUMPAD_SUBTRACT:
        return AKEYCODE_NUMPAD_SUBTRACT;
    case KeyCode::NUMPAD_MULTIPLY:
        return AKEYCODE_NUMPAD_MULTIPLY;
    case KeyCode::NUMPAD_DIVIDE:
        return AKEYCODE_NUMPAD_DIVIDE;
    case KeyCode::PERIOD:
        return AKEYCODE_PERIOD;
    case KeyCode::NUMPAD_DECIMAL:
        return AKEYCODE_NUMPAD_DOT;
    case KeyCode::SLASH:
        return AKEYCODE_SLASH;
    case KeyCode::GRAVE:
        return AKEYCODE_GRAVE;
    case KeyCode::LEFT_BRACKET:
        return AKEYCODE_LEFT_BRACKET;
    case KeyCode::BACKSLASH:
        return AKEYCODE_BACKSLASH;
    case KeyCode::RIGHT_BRACKET:
        return AKEYCODE_RIGHT_BRACKET;
    case KeyCode::APOSTROPHE:
        return AKEYCODE_APOSTROPHE;
    case KeyCode::MENU:
        return AKEYCODE_MENU;
    case KeyCode::LEFT_SUPER:
        return AKEYCODE_META_LEFT;
    case KeyCode::RIGHT_SUPER:
        return AKEYCODE_META_RIGHT;
    case KeyCode::LEFT_ALT:
        return AKEYCODE_ALT_LEFT;
    case KeyCode::RIGHT_ALT:
        return AKEYCODE_ALT_RIGHT;
    default:
        return AKEYCODE_UNKNOWN;
    }
}

int WindowCallbacks::mapGamepadToAndroidKey(GamepadButtonId btn) {
    switch(btn) {
    case GamepadButtonId::A:
        return AKEYCODE_BUTTON_A;
    case GamepadButtonId::B:
        return AKEYCODE_BUTTON_B;
    case GamepadButtonId::X:
        return AKEYCODE_BUTTON_X;
    case GamepadButtonId::Y:
        return AKEYCODE_BUTTON_Y;
    case GamepadButtonId::LB:
        return AKEYCODE_BUTTON_L1;
    case GamepadButtonId::RB:
        return AKEYCODE_BUTTON_R1;
    case GamepadButtonId::BACK:
        return AKEYCODE_BUTTON_SELECT;
    case GamepadButtonId::START:
        return AKEYCODE_BUTTON_START;
    case GamepadButtonId::GUIDE:
        return AKEYCODE_BUTTON_MODE;
    case GamepadButtonId::LEFT_STICK:
        return AKEYCODE_BUTTON_THUMBL;
    case GamepadButtonId::RIGHT_STICK:
        return AKEYCODE_BUTTON_THUMBR;
    case GamepadButtonId::DPAD_UP:
        return AKEYCODE_DPAD_UP;
    case GamepadButtonId::DPAD_RIGHT:
        return AKEYCODE_DPAD_RIGHT;
    case GamepadButtonId::DPAD_DOWN:
        return AKEYCODE_DPAD_DOWN;
    case GamepadButtonId::DPAD_LEFT:
        return AKEYCODE_DPAD_LEFT;
    default:
        return -1;
    }
}
