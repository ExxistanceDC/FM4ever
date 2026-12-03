// The pad connection check, development build only: which connection of an
// Xbox One / Series pad reaches its trigger motors. Every pad that connects gets one log line
// ([padcheck]: name, ids, SDL's joystick backend, path, connection, rumble capabilities); a key
// (bind_trigger_rumble_test, F8) runs a short trigger-motor test on the pad in use. (SDL's RawInput
// route, which reaches Xbox pads' trigger motors through Windows.Gaming.Input, is on in every build:
// fm4_pad_rawinput, app\scripted_input.cpp.)
#pragma once

namespace rex::input {
class InputSystem;
}

namespace fm4::pad_check {

// Once the input system exists: the route's log line, the connect log and the test key.
void Start(rex::input::InputSystem* input_system);

// At shutdown: stops the log thread and any test in progress (triggers left at rest).
void Stop();

}  // namespace fm4::pad_check
