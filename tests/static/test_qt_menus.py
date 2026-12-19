"""The SwiftUI workbench owns the shared desktop menu titles and order."""

from pathlib import Path
import re

UI = Path(__file__).resolve().parents[2] / "ui"
SWIFT = (UI / "macos/Sources/App/TsugumiApp.swift").read_text(encoding="utf-8")
QT = (UI / "qt/AppMenu.qml").read_text(encoding="utf-8")


def test_workflow_menu_follows_swiftui():
    # A SwiftUI section appears as a non-selectable heading in Qt.
    swift = SWIFT.split('CommandMenu("Workflow") {', 1)[1].split("CommandGroup(", 1)[0]
    qt = QT.split('title: "Workflow"', 1)[1].split("Menu {", 1)[0]
    expected = re.findall(r'(?:Button|Section)\("([^"]+)"\)', swift)
    assert expected
    assert re.findall(r'label:\s*"([^"]+)"', qt) == expected


def test_file_and_edit_commands_follow_swiftui():
    # Standard OS items can be interspersed with the app commands.
    groups = dict(re.findall(r"CommandGroup\(\w+: \.(\w+)\) \{(.*?)\n    \}", SWIFT, re.S))
    for title, sections in (("ファイル", ("newItem", "saveItem")), ("編集", ("undoRedo", "textEditing"))):
        qt = QT.split(f'title: bar.l("{title}")', 1)[1].split("Menu {", 1)[0]
        expected = [label for group in sections for label in re.findall(r'Button\("([^"]+)"\)', groups[group])]
        assert expected
        actual = re.findall(r'label:\s*"([^"]+)"', qt)
        assert [name for name in actual if name in expected] == expected


def test_menu_shortcuts_follow_swiftui_defaults():
    prefs = (UI / "macos/Sources/App/Settings/AppPreferences.swift").read_text(encoding="utf-8")
    # On macOS Qt maps Ctrl to Command and Meta to the physical Control key.
    modifiers = (("command", "Ctrl"), ("option", "Alt"), ("control", "Meta"), ("shift", "Shift"))
    defaults = {}
    for name, key, flags in re.findall(r'case \.(\w+): return KeyBinding\(key: "([^"]+)"([^)]*)\)', prefs):
        mods = [qt for swift, qt in modifiers if f"{swift}: true" in flags]
        defaults[name] = "+" if key == "=" and mods == ["Shift"] else "+".join([*mods, key.upper()])

    swift = SWIFT.split("CommandGroup(replacing: .newItem)", 1)[1].split("CommandGroup(after: .windowList)", 1)[0]
    buttons = re.split(r'Button\("([^"]+)"\)', swift)
    expected = {}
    for title, body in zip(buttons[1::2], buttons[2::2]):
        shortcut = re.search(r'\.shortcut\(\.(\w+)', body)
        if shortcut:
            expected[title] = defaults[shortcut[1]]
    # The macOS branch comes first for platform-specific key sequences.
    actual = dict(re.findall(r'label:\s*"([^"]+)"[^{}]*?keys:\s*[^;"{}]*"([^"]+)"', QT))
    assert expected
    assert {title: actual.get(title) for title in expected} == expected
