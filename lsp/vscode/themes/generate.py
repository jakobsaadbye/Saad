import json, sys, os
out = sys.argv[1]

# Xcode "Default (Dark)" / "Default (Light)" source colors (from the .xccolortheme files)
P = {
 "dark": dict(
  bg="#1F1F24", fg="#FFFFFFD9", line="#23252B", sel="#515B70", cursor="#FFFFFF",
  comment="#6C7986", mark="#92A1B1", string="#FC6A5D", number="#D0BF69", char="#D0BF69",
  keyword="#FC5FA3", preproc="#FD8F3F", url="#5482FF", attr="#BF8555", regex="#FF8170",
  declType="#5DD8FF", declOther="#41A1C0",
  projType="#9EF1DD", projFunc="#67B7A4", sysType="#D0A8FF", sysFunc="#A167E6",
  gutter="#747478", gutterActive="#FFFFFF", invis="#424242",
  side="#252529", chrome="#2B2B30", border="#0E0E10", accent="#0A84FF", panel="#1F1F24",
  input="#38383D", hover="#FFFFFF14", listSel="#0A84FF66", listInactive="#FFFFFF1A", widget="#2B2B30",
  find="#FFD60A66", findOther="#FFD60A33", wordHl="#FFFFFF1F", bracket="#FFFFFF33",
  muted="#98989D", err="#FF453A", warn="#FFD60A", info="#0A84FF", ok="#32D74B", type="dark"),
 "light": dict(
  bg="#FFFFFF", fg="#000000D9", line="#E8F2FF", sel="#A4CDFF", cursor="#000000",
  comment="#5D6C79", mark="#4A5560", string="#C41A16", number="#1C00CF", char="#1C00CF",
  keyword="#9B2393", preproc="#643820", url="#0E0EFF", attr="#815F03", regex="#D12F1B",
  declType="#0B4F79", declOther="#0F68A0",
  projType="#1C464A", projFunc="#326D74", sysType="#3900A0", sysFunc="#6C36A9",
  gutter="#A6A6A6", gutterActive="#000000", invis="#D6D6D6",
  side="#F5F5F7", chrome="#ECECEC", border="#D8D8DA", accent="#007AFF", panel="#FFFFFF",
  input="#FFFFFF", hover="#0000000D", listSel="#007AFF40", listInactive="#0000001A", widget="#F5F5F7",
  find="#FFE65999", findOther="#FFE65955", wordHl="#0000001A", bracket="#00000026",
  muted="#6E6E73", err="#FF3B30", warn="#C9A100", info="#007AFF", ok="#28A745", type="light"),
}

def theme(name, c):
    # Names from the standard library get the same colors as the program's own (Xcode's "Project" colors), so a
    # call is green wherever the function is declared. Delete this line for Xcode's purple "Other" colors of std
    c = dict(c, sysType=c["projType"], sysFunc=c["projFunc"])
    def r(scope, color, style=None):
        s = {"foreground": color}
        if style is not None: s["fontStyle"] = style
        return {"scope": scope, "settings": s}
    tokens = [
        {"settings": {"foreground": c["fg"], "background": c["bg"]}},
        # Plain text: Xcode leaves operators, punctuation, locals and parameters uncolored
        r(["keyword.operator", "punctuation", "variable", "variable.parameter", "meta.brace",
           "entity.name.namespace", "entity.name.variable", "support.variable"], c["fg"], ""),
        r(["comment", "punctuation.definition.comment", "comment.block.documentation"], c["comment"], ""),
        r(["comment.line.mark.saad", "comment.line.mark", "storage.type.class.jsdoc", "keyword.other.documentation",
           "comment.block.documentation keyword", "comment.block.documentation storage"], c["mark"], "bold"),
        r(["string", "punctuation.definition.string", "constant.character.escape", "constant.other.placeholder",
           "string.quoted.double constant"], c["string"], ""),
        r(["string.quoted.single.saad", "string.quoted.single.saad constant.character.escape", "constant.character",
           "string.quoted.single.c"], c["char"], ""),
        r(["constant.numeric", "keyword.other.unit"], c["number"], ""),
        r(["string.regexp"], c["regex"], ""),
        r(["markup.underline.link", "string.other.link", "constant.other.reference.link"], c["url"], ""),
        # Keywords, primitive types and true/false/null/self are keywords in Xcode (C, Obj-C, Swift): bold
        r(["keyword", "storage.type", "storage.modifier", "storage.type.primitive", "constant.language",
           "variable.language", "keyword.control", "keyword.declaration", "keyword.other"], c["keyword"], "bold"),
        # ...but operators stay plain even though they live under keyword.*
        r(["keyword.operator", "keyword.operator.declaration.saad", "keyword.operator.arrow.saad",
           "keyword.operator.range.saad", "keyword.operator.new", "keyword.operator.expression"], c["fg"], ""),
        r(["keyword.control.directive", "meta.preprocessor", "punctuation.definition.directive",
           "entity.name.function.preprocessor", "constant.language.target.saad", "meta.preprocessor.macro"], c["preproc"], ""),
        r(["entity.other.attribute-name", "storage.type.annotation", "meta.attribute", "punctuation.definition.annotation"], c["attr"], ""),
        # Declarations
        r(["entity.name.type.declaration", "entity.name.type.class", "entity.name.type.struct", "entity.name.type.enum",
           "entity.name.type.interface", "entity.name.type.union", "entity.name.class"], c["declType"], ""),
        r(["entity.name.function.declaration", "meta.function.definition entity.name.function",
           "meta.definition.function entity.name.function", "entity.name.function.definition"], c["declOther"], ""),
        # Uses of the program's own names (the grammar's guess; semantic tokens refine it)
        r(["entity.name.type", "entity.name.class", "entity.other.inherited-class"], c["projType"], ""),
        r(["entity.name.function", "entity.name.function.call", "entity.name.function.member",
           "variable.other.constant", "variable.other.enummember", "entity.name.constant",
           "variable.other.property", "variable.other.member"], c["projFunc"], ""),
        # Library names (other languages' grammars mark these as support.*)
        r(["support.type", "support.class", "entity.name.type.library"], c["sysType"], ""),
        r(["support.function", "support.constant", "support.other", "variable.other.property.library"], c["sysFunc"], ""),
        # Markup / misc
        r(["markup.heading", "entity.name.section"], c["keyword"], "bold"),
        r(["markup.bold"], c["fg"], "bold"),
        r(["markup.italic"], c["fg"], "italic"),
        r(["markup.inline.raw", "markup.fenced_code"], c["string"], ""),
        r(["entity.name.tag"], c["keyword"], "bold"),
        r(["support.type.property-name.json", "support.type.property-name"], c["projFunc"], ""),
        r(["invalid"], c["err"], ""),
    ]

    # Semantic tokens from the Saad language server. Xcode colors names by where they come from:
    # the project's own (teal) or a library's (purple), and declarations by kind
    sem = {}
    typeKinds = ["type", "struct", "enum", "class", "interface", "typeParameter"]
    for k in typeKinds:
        sem[k] = c["projType"]
        sem[k + ".defaultLibrary"] = c["sysType"]
        sem[k + ".declaration"] = c["declType"]
        sem[k + ".declaration.defaultLibrary"] = c["declType"]
    # Functions and methods: Xcode's declaration color where declared, teal (or purple from std) where used
    for k in ["function", "method"]:
        sem[k] = c["projFunc"]
        sem[k + ".defaultLibrary"] = c["sysFunc"]
        sem[k + ".declaration"] = c["declOther"]
        sem[k + ".declaration.defaultLibrary"] = c["declOther"]
    # Fields, enum values and constants: one color wherever the name is, so 'x: int;' and 'p.x' match
    for k in ["property", "enumMember", "variable.readonly"]:
        sem[k] = c["projFunc"]
        sem[k + ".defaultLibrary"] = c["sysFunc"]
        sem[k + ".declaration"] = c["projFunc"]
        sem[k + ".declaration.defaultLibrary"] = c["sysFunc"]
    # Locals and parameters: plain text, declared or used, like Xcode shows C
    for k in ["variable", "parameter"]:
        sem[k] = c["fg"]
        sem[k + ".declaration"] = c["fg"]
        sem[k + ".declaration.defaultLibrary"] = c["fg"]
    sem["namespace"] = c["fg"]
    sem["operator"] = c["fg"]
    sem["operator.overloaded"] = c["projFunc"]
    sem["operator.overloaded.defaultLibrary"] = c["sysFunc"]
    sem["macro"] = c["preproc"]
    sem["keyword"] = {"foreground": c["keyword"], "bold": True}

    t = c
    colors = {
        "focusBorder": t["accent"] + "99",
        "foreground": t["fg"],
        "descriptionForeground": t["muted"],
        "errorForeground": t["err"],
        "selection.background": t["sel"],
        "widget.shadow": "#00000040",
        "editor.background": t["bg"],
        "editor.foreground": t["fg"],
        "editorCursor.foreground": t["cursor"],
        "editor.selectionBackground": t["sel"],
        "editor.inactiveSelectionBackground": t["sel"] + "99",
        "editor.selectionHighlightBackground": t["wordHl"],
        "editor.wordHighlightBackground": t["wordHl"],
        "editor.wordHighlightStrongBackground": t["wordHl"],
        "editor.lineHighlightBackground": t["line"],
        "editor.lineHighlightBorder": "#00000000",
        "editor.findMatchBackground": t["find"],
        "editor.findMatchHighlightBackground": t["findOther"],
        "editor.findMatchBorder": "#00000000",
        "editorLineNumber.foreground": t["gutter"],
        "editorLineNumber.activeForeground": t["gutterActive"],
        "editorWhitespace.foreground": t["invis"],
        "editorIndentGuide.background1": "#00000000",
        "editorIndentGuide.activeBackground1": "#00000000",
        "editorRuler.foreground": t["invis"],
        "editorBracketMatch.background": t["bracket"],
        "editorBracketMatch.border": "#00000000",
        "editorGutter.background": t["bg"],
        "editorError.foreground": t["err"],
        "editorWarning.foreground": t["warn"],
        "editorInfo.foreground": t["info"],
        "editorOverviewRuler.border": "#00000000",
        "editorWidget.background": t["widget"],
        "editorWidget.border": t["border"],
        "editorSuggestWidget.background": t["widget"],
        "editorSuggestWidget.border": t["border"],
        "editorSuggestWidget.selectedBackground": t["accent"],
        "editorSuggestWidget.selectedForeground": "#FFFFFF",
        "editorSuggestWidget.highlightForeground": t["accent"] if c["type"] == "light" else "#FFFFFF",
        "editorSuggestWidget.focusHighlightForeground": "#FFFFFF",
        "editorHoverWidget.background": t["widget"],
        "editorHoverWidget.border": t["border"],
        "editorGroupHeader.tabsBackground": t["chrome"],
        "editorGroupHeader.tabsBorder": t["border"],
        "editorGroup.border": t["border"],
        "tab.activeBackground": t["bg"],
        "tab.activeForeground": t["fg"],
        "tab.inactiveBackground": t["chrome"],
        "tab.inactiveForeground": t["muted"],
        "tab.border": t["border"],
        "tab.activeBorderTop": "#00000000",
        "tab.hoverBackground": t["hover"],
        "breadcrumb.background": t["bg"],
        "breadcrumb.foreground": t["muted"],
        "breadcrumb.focusForeground": t["fg"],
        "titleBar.activeBackground": t["chrome"],
        "titleBar.activeForeground": t["fg"],
        "titleBar.inactiveBackground": t["chrome"],
        "titleBar.inactiveForeground": t["muted"],
        "titleBar.border": t["border"],
        "activityBar.background": t["side"],
        "activityBar.foreground": t["fg"],
        "activityBar.inactiveForeground": t["muted"],
        "activityBar.border": t["border"],
        "activityBar.activeBorder": t["accent"],
        "activityBarBadge.background": t["accent"],
        "activityBarBadge.foreground": "#FFFFFF",
        "sideBar.background": t["side"],
        "sideBar.foreground": t["fg"],
        "sideBar.border": t["border"],
        "sideBarTitle.foreground": t["muted"],
        "sideBarSectionHeader.background": t["side"],
        "sideBarSectionHeader.foreground": t["muted"],
        "sideBarSectionHeader.border": "#00000000",
        "list.activeSelectionBackground": t["accent"],
        "list.activeSelectionForeground": "#FFFFFF",
        "list.inactiveSelectionBackground": t["listInactive"],
        "list.hoverBackground": t["hover"],
        "list.focusOutline": "#00000000",
        "list.highlightForeground": t["accent"] if c["type"] == "light" else "#FFFFFF",
        "list.errorForeground": t["err"],
        "list.warningForeground": t["warn"],
        "tree.indentGuidesStroke": "#00000000",
        "statusBar.background": t["chrome"],
        "statusBar.foreground": t["muted"],
        "statusBar.border": t["border"],
        "statusBar.noFolderBackground": t["chrome"],
        "statusBar.debuggingBackground": t["accent"],
        "statusBar.debuggingForeground": "#FFFFFF",
        "statusBarItem.remoteBackground": t["chrome"],
        "statusBarItem.remoteForeground": t["muted"],
        "panel.background": t["panel"],
        "panel.border": t["border"],
        "panelTitle.activeForeground": t["fg"],
        "panelTitle.inactiveForeground": t["muted"],
        "panelTitle.activeBorder": t["accent"],
        "terminal.background": t["panel"],
        "terminal.foreground": t["fg"],
        "terminalCursor.foreground": t["cursor"],
        "input.background": t["input"],
        "input.border": t["border"],
        "input.foreground": t["fg"],
        "input.placeholderForeground": t["muted"],
        "dropdown.background": t["input"],
        "dropdown.border": t["border"],
        "button.background": t["accent"],
        "button.foreground": "#FFFFFF",
        "button.hoverBackground": t["accent"] + "D9",
        "badge.background": t["accent"],
        "badge.foreground": "#FFFFFF",
        "progressBar.background": t["accent"],
        "scrollbarSlider.background": t["fg"][:7] + "26",
        "scrollbarSlider.hoverBackground": t["fg"][:7] + "40",
        "scrollbarSlider.activeBackground": t["fg"][:7] + "59",
        "scrollbar.shadow": "#00000000",
        "minimap.background": t["bg"],
        "quickInput.background": t["widget"],
        "quickInputList.focusBackground": t["accent"],
        "quickInputList.focusForeground": "#FFFFFF",
        "pickerGroup.foreground": t["muted"],
        "pickerGroup.border": t["border"],
        "menu.background": t["widget"],
        "menu.selectionBackground": t["accent"],
        "menu.selectionForeground": "#FFFFFF",
        "gitDecoration.modifiedResourceForeground": t["muted"],
        "gitDecoration.untrackedResourceForeground": t["ok"],
        "gitDecoration.deletedResourceForeground": t["err"],
        "editorGutter.modifiedBackground": t["accent"],
        "editorGutter.addedBackground": t["accent"],
        "editorGutter.deletedBackground": t["accent"],
        "debugToolBar.background": t["widget"],
        "editor.stackFrameHighlightBackground": "#5EB14A33" if c["type"] == "dark" else "#C9F2C1",
        "editor.focusedStackFrameHighlightBackground": "#5EB14A4D" if c["type"] == "dark" else "#B5EBAB",
        "debugIcon.breakpointForeground": t["accent"],
    }
    return {
        "$schema": "vscode://schemas/color-theme",
        "name": name,
        "type": c["type"],
        "semanticHighlighting": True,
        "colors": colors,
        "tokenColors": tokens,
        "semanticTokenColors": sem,
    }

os.makedirs(out, exist_ok=True)
for key, name, fn in [("dark", "Xcode Dark (Saad)", "xcode-dark-color-theme.json"),
                      ("light", "Xcode Light (Saad)", "xcode-light-color-theme.json")]:
    with open(os.path.join(out, fn), "w", newline="\r\n") as f:
        json.dump(theme(name, P[key]), f, indent=2)
        f.write("\n")
print("ok")
