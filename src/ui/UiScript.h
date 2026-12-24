// Yeria - a script that drives the program as a person would (clicks, typing, menus), for testing
// without a screen: yeria -platform offscreen with YERIA_UISCRIPT=<file>. Nothing is shown and the
// person's own mouse and keyboard are not touched. Not used otherwise.
//
// One command a line:
//   open <file>            zoom <percent>         wait <ms>
//   click <text>           ctrlclick <text>       dblclick <text>     (the first place the text is)
//   type <text>            press <key>  (Enter, Escape, End, Home, Backspace, Delete, Left, Right, Tab)
//   action <menu item>     shot <png file>        saveas <pdf file>   log <words>     quit
//   answer <button>  (of the window asking)        title  (logs the window's title)   clickat <x> <y> (page points)
//   keys Ctrl+G   hebkeys Ctrl+G  (the same place on a Hebrew keyboard)      focus <name of a box>
//   pick <item of a list>    shotwin <png file>  (the window open over the program)    resize <w> <h>
#pragma once

#include <QString>

namespace yeria {

class MainWindow;

void runUiScript(MainWindow* window, const QString& scriptPath, const QString& logPath);

}  // namespace yeria
