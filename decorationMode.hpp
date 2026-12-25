#pragma once

#include <hyprland/src/desktop/DesktopTypes.hpp>

// Whether a window has asked the compositor to decorate it, through
// xdg-decoration. A browser set to use the system title bar asks; one drawing
// its own frame asks for client-side decorations, or for nothing.
bool omarchyWantsServerDecorations(PHLWINDOW window);

// Hyprland answers every xdg-decoration request with server-side, and a client
// that follows the answer drops its own frame. While on, a window that asks for
// client-side decorations is told it has them, in the same answer, so it never
// draws a frame without either. Off gives the answering back to Hyprland.
void omarchyAnswerClientDecorations(PHLWINDOW window, bool answer);

// Gives every window's answering back to Hyprland. The answers are this
// library's code, so none may be left behind when it unloads.
void omarchyRestoreDecorationAnswers();
