import QtQuick
import QtQuick.Controls
import Quickshell
import Quickshell.Io
import qs.Commons
import qs.Commons as Commons
import qs.Ui

// Bar panel for the omarchy-compiz Hyprland plugin. Every change goes through
// omarchy-compiz-ctl, which saves it to looknfeel.lua and applies it live; the
// panel reads the live values back with `omarchy-compiz-ctl dump` when it opens.
//
// Left click opens the panel, right click turns the effects on or off.
// Keyboard: j/k move between rows, h/l step through a row's choices,
// Enter toggles or opens the row's dropdown.
Panel {
  id: root
  moduleName: "omarchy-compiz"
  ipcTarget: "omarchy-compiz"
  implicitWidth: button.implicitWidth
  implicitHeight: button.implicitHeight

  readonly property string ctl: Quickshell.env("HOME") + "/.local/bin/omarchy-compiz-ctl"
  readonly property string weatherBin: Quickshell.env("HOME") + "/.local/bin/omarchy-compiz-weather"
  property string weatherSummary: ""
  property string weatherMode: "live"

  readonly property color foreground: bar ? bar.foreground : Commons.Color.foreground
  readonly property color background: bar ? bar.background : Commons.Color.background
  readonly property color accent: Commons.Color.accent
  readonly property string fontFamily: bar ? bar.fontFamily : Style.font.family
  // Dropdown lists float over the rows below them, so they must be opaque
  // even when the bar (and its theme color) is glassy.
  readonly property color solidBackground: {
    var c = Commons.Color.popups.background
    return Qt.rgba(c.r, c.g, c.b, 1)
  }

  Translations { id: strings; directory: Qt.resolvedUrl("i18n") }

  // ---- Settings ---------------------------------------------------------------

  property bool loaded: false
  property var fx: ({})   // only known keys with valid values (see accept())

  readonly property var choices: ({
    open_effect: ["none", "pop", "glide", "decode", "shatter", "burn", "dust", "lamp"],
    close_effect: ["none", "pop", "glide", "decode", "shatter", "burn", "dust", "lamp"],
    panel_effect: ["none", "unfold", "decode", "pop", "glide"],
    wobbly_style: ["subtle", "classic", "jelly"],
    workspace_motion: ["off", "glide", "bounce", "jelly"],
    snow_amount: ["light", "normal", "heavy", "blizzard"],
    snow_wind: ["calm", "breezy", "windy"],
    snow_layer: ["behind", "front"],
    rain_amount: ["drizzle", "rain", "downpour", "storm"],
    rain_layer: ["behind", "front"],
    matrix_color: ["green", "theme"],
    matrix_amount: ["sparse", "normal", "dense"],
    matrix_layer: ["behind", "front"],
    ambient: ["none", "leaves", "blossoms", "fireflies", "stars", "aurora"],
    ambient_amount: ["light", "normal", "heavy"],
    ambient_layer: ["behind", "front"],
    ambient_color: ["natural", "theme"],
    cursor_trail: ["none", "sparkles"]
  })
  readonly property var bools: ["enabled", "snow", "rain", "matrix", "wobbly", "cursor_find", "firepaint", "water", "follow_weather"]

  function accept(parsed) {
    var out = {}
    for (var i = 0; i < bools.length; i++)
      if (typeof parsed[bools[i]] === "boolean") out[bools[i]] = parsed[bools[i]]
    for (var key in choices)
      if (choices[key].indexOf(parsed[key]) >= 0) out[key] = parsed[key]
    if (typeof parsed.duration_ms === "number" && parsed.duration_ms >= 0 && parsed.duration_ms <= 10000)
      out.duration_ms = Math.round(parsed.duration_ms)
    return out
  }

  function val(key, fallback) { return key in fx ? fx[key] : fallback }

  // set("snow", true, "rain", false, …): update the panel at once, then save + apply
  function set() {
    var next = Object.assign({}, fx)
    var args = [ctl, "set", "-q"]
    for (var i = 0; i + 1 < arguments.length; i += 2) {
      next[arguments[i]] = arguments[i + 1]
      args.push(String(arguments[i]), String(arguments[i + 1]))
    }
    fx = next
    Quickshell.execDetached(args)
    refreshLater.restart()
  }

  function refresh() {
    if (!dumpProc.running) dumpProc.running = true
    if (!weatherProc.running) weatherProc.running = true
  }

  Process {
    id: weatherProc
    command: [root.weatherBin, "--status-json"]
    stdout: StdioCollector {
      onStreamFinished: {
        try {
          var parsed = JSON.parse(text.trim())
          if (parsed && typeof parsed.summary === "string" && parsed.summary !== "")
            root.weatherSummary = parsed.summary
          if (parsed && typeof parsed.mode === "string" && parsed.mode !== "")
            root.weatherMode = parsed.mode
        } catch (e) {}
      }
    }
  }

  Process {
    id: dumpProc
    command: [root.ctl, "dump"]
    stdout: StdioCollector {
      onStreamFinished: {
        var parsed = null
        try { parsed = JSON.parse(text.slice(0, 16384)) } catch (e) { parsed = null }
        root.fx = parsed && typeof parsed === "object" ? root.accept(parsed) : ({})
        root.loaded = "enabled" in root.fx
      }
    }
  }

  // re-read after a change, once Hyprland has applied it
  Timer { id: refreshLater; interval: 600; onTriggered: root.refresh() }

  Component.onCompleted: refresh()

  readonly property bool fxOn: val("enabled", true)
  readonly property bool followWeather: val("follow_weather", false)
  readonly property string desktop: val("matrix", false) ? "matrix" : val("snow", false) ? "snow" : val("rain", false) ? "rain"
    : val("ambient", "none") !== "none" ? val("ambient", "none") : "off"
  readonly property var switchRows: ["follow_weather", "water", "sparkles", "cursor_find", "firepaint"]
  function switchValue(key) { return key === "sparkles" ? val("cursor_trail", "none") === "sparkles" : val(key, false) }
  function flip(key) {
    if (key === "sparkles") set("cursor_trail", switchValue(key) ? "none" : "sparkles")
    else if (key === "follow_weather") {
      var nextOn = !switchValue(key)
      if (nextOn) {
        set("follow_weather", true, "snow", false, "rain", false, "matrix", false, "ambient", "none")
        Quickshell.execDetached([root.weatherBin])
      } else {
        set("follow_weather", false)
      }
    }
    else set(key, !switchValue(key))
  }
  readonly property string speed: {
    var d = val("duration_ms", 550)
    return d <= 450 ? "350" : d <= 750 ? "550" : "900"
  }
  readonly property string wobble: val("wobbly", false) ? val("wobbly_style", "classic") : "off"

  // ---- Rows: one table drives the controls and the keyboard cursor --------------

  function opts(keys, prefix) {
    return keys.map(function(v) { return { value: v, label: strings.t(prefix ? prefix + "." + v : v) } })
  }

  function rowOptions(key) {
    switch (key) {
    case "open_effect": case "close_effect": case "panel_effect": return opts(choices[key], "effect")
    case "speed": return [{ value: "350", label: strings.t("speed.fast") }, { value: "550", label: strings.t("speed.normal") }, { value: "900", label: strings.t("speed.slow") }]
    case "wobble": return [{ value: "off", label: strings.t("off") }].concat(opts(choices.wobbly_style, "wobbly"))
    case "workspace_motion": return [{ value: "off", label: strings.t("off") }].concat(opts(["glide", "bounce", "jelly"], "workspace"))
    case "desktop": return [{ value: "off", label: strings.t("off") }].concat(opts(["snow", "rain", "matrix", "leaves", "blossoms", "fireflies", "stars", "aurora"], "desktop"))
    case "weather_preview": return opts(["live", "sunrise", "sunny", "cloudy", "sunset", "night", "fog", "rain", "storm", "snow"], "weather")
    case "ambient_amount": return opts(choices.ambient_amount, "amount")
    case "ambient_layer": return opts(choices.ambient_layer, "layer")
    case "ambient_color": return opts(choices.ambient_color, "color")
    case "snow_amount": case "rain_amount": case "matrix_amount": return opts(choices[key], "amount")
    case "snow_wind": return opts(choices.snow_wind, "wind")
    case "snow_layer": case "rain_layer": case "matrix_layer": return opts(choices[key], "layer")
    case "matrix_color": return opts(choices.matrix_color, "color")
    }
    return []
  }

  function rowValue(key) {
    switch (key) {
    case "speed": return speed
    case "wobble": return wobble
    case "desktop": return desktop
    case "weather_preview": return weatherMode
    case "open_effect": return val(key, "pop")
    case "close_effect": return val(key, "shatter")
    case "panel_effect": return val(key, "unfold")
    case "workspace_motion": return val(key, "off")
    }
    return String(val(key, choices[key] ? choices[key][0] : ""))
  }

  function pick(key, v) {
    switch (key) {
    case "speed": set("duration_ms", Number(v)); break
    case "wobble": if (v === "off") set("wobbly", false); else set("wobbly", true, "wobbly_style", v); break
    case "desktop":
      set("follow_weather", false, "snow", v === "snow", "rain", v === "rain", "matrix", v === "matrix",
          "ambient", ["leaves", "blossoms", "fireflies", "stars", "aurora"].indexOf(v) >= 0 ? v : "none")
      break
    case "weather_preview":
      weatherMode = v
      Quickshell.execDetached([root.weatherBin, "--demo", v])
      refreshLater.restart()
      break
    case "workspace_motion":
      // jelly lands with a wobble, so it needs wobbly windows on
      if (v === "jelly" && !val("wobbly", false)) set(key, v, "wobbly", true)
      else set(key, v)
      break
    default: set(key, v)
    }
  }

  readonly property var weatherRows: desktop === "snow" ? ["snow_amount", "snow_wind", "snow_layer"]
    : desktop === "rain" ? ["rain_amount", "rain_layer"]
    : desktop === "matrix" ? ["matrix_amount", "matrix_color", "matrix_layer"]
    : desktop === "stars" || desktop === "aurora" ? ["ambient_amount", "ambient_color"]
    : desktop !== "off" ? ["ambient_amount", "ambient_color", "ambient_layer"] : []

  // ---- Keyboard cursor ------------------------------------------------------------

  property bool cursorActive: false
  property string cursorRow: "enabled"
  readonly property var cursorRows: {
    var rows = ["enabled"]
    if (!loaded) return rows
    rows.push("open_effect", "close_effect")
    if ("panel_effect" in fx) rows.push("panel_effect")
    rows.push("speed", "wobble", "workspace_motion")
    if ("follow_weather" in fx) rows.push("follow_weather")
    if (followWeather) rows.push("weather_preview")
    rows.push("desktop")
    if (!followWeather) rows = rows.concat(weatherRows)
    if ("water" in fx) rows = rows.concat(["water", "sparkles", "cursor_find", "firepaint"])
    return rows.concat(["preview"])
  }
  onCursorRowsChanged: if (cursorRows.indexOf(cursorRow) < 0) cursorRow = "desktop"

  property Item openDropdown: null
  readonly property bool dropdownOpen: openDropdown !== null && openDropdown.popupOpen === true

  function setCursor(key) {
    if (dropdownOpen) return
    cursorActive = true
    cursorRow = key
  }
  function moveCursor(dy) {
    var i = Math.max(0, cursorRows.indexOf(cursorRow))
    cursorRow = cursorRows[Math.max(0, Math.min(cursorRows.length - 1, i + dy))]
  }
  function adjustCursor(dx) {
    if (cursorRow === "enabled") { if (fxOn !== dx > 0) set("enabled", dx > 0); return }
    if (switchRows.indexOf(cursorRow) >= 0) { if (switchValue(cursorRow) !== dx > 0) flip(cursorRow); return }
    var o = rowOptions(cursorRow)
    if (!o.length) return
    var i = o.findIndex(function(x) { return x.value === rowValue(cursorRow) })
    var j = Math.max(0, Math.min(o.length - 1, i + dx))
    if (j !== i) pick(cursorRow, o[j].value)
  }
  function activateCursor() {
    if (cursorRow === "enabled") set("enabled", !fxOn)
    else if (cursorRow === "preview") preview()
    else if (switchRows.indexOf(cursorRow) >= 0) flip(cursorRow)
    else if (rowItems[cursorRow] && rowItems[cursorRow].toggle) rowItems[cursorRow].toggle()
    else adjustCursor(1)
  }

  property var rowItems: ({})
  function registerRow(key, item) { var m = Object.assign({}, rowItems); m[key] = item; rowItems = m }

  function preview() {
    close()
    Quickshell.execDetached([root.ctl, "preview"])
  }

  onOpenedChanged: {
    if (opened) {
      cursorActive = false
      cursorRow = "enabled"
      refresh()
    } else if (openDropdown) {
      openDropdown.close()
    }
  }

  // ---- Bar icon -----------------------------------------------------------------

  BarIconButton {
    id: button
    anchors.fill: parent
    bar: root.bar
    text: "\u{F0674}"
    dimmed: root.loaded && !root.fxOn
    tooltipText: root.loaded && !root.fxOn ? strings.t("tooltip.off") : strings.t("tooltip")
    onPressed: function(mouseButton) {
      if (mouseButton === Qt.RightButton) {
        if (root.loaded) root.set("enabled", !root.fxOn)
      } else {
        root.toggle()
      }
    }
  }

  // ---- Layout -------------------------------------------------------------------

  readonly property int rowInset: Style.space(6)
  readonly property int rowHeight: Style.space(30)
  readonly property int panelWidth: panel.fittedContentWidth(Style.space(410))
  readonly property int controlColumn: Math.round((panelWidth - rowInset * 2) * 0.62)

  component Txt: Text {
    textFormat: Text.PlainText
    color: root.foreground
    font.family: root.fontFamily
    font.pixelSize: Style.font.body
    elide: Text.ElideRight
  }

  component SectionTitle: PanelSectionHeader {
    foreground: root.foreground
    fontFamily: root.fontFamily
    bottomPadding: Style.space(4)
  }

  // Equal-width chips from the kit's Button.
  component Segmented: Row {
    id: seg
    property var options: []
    property string value: ""
    property bool hasCursor: false
    property real fontSize: Style.font.bodySmall
    property real padY: Style.space(4)
    readonly property int chipWidth: options.length > 0 ? Math.floor((width - spacing * (options.length - 1)) / options.length) : 0
    signal picked(string value)
    signal chipHovered()
    spacing: Style.spacing.sm

    Repeater {
      model: seg.options
      delegate: Button {
        required property var modelData
        required property int index
        width: index === seg.options.length - 1 ? seg.width - (seg.chipWidth + seg.spacing) * index : seg.chipWidth
        text: modelData.label
        selected: modelData.value === seg.value
        hasCursor: seg.hasCursor && selected
        bordered: true
        horizontalPadding: Style.spacing.xs
        verticalPadding: seg.padY
        foreground: root.foreground
        background: root.background
        accent: root.accent
        fontFamily: root.fontFamily
        fontSize: seg.fontSize
        onClicked: seg.picked(modelData.value)
        onHovered: function(isHovered) { if (isHovered) seg.chipHovered() }
      }
    }
  }

  // Label on the leading edge, control in a shared trailing column.
  component SettingRow: CursorSurface {
    id: row
    property string rowKey: ""
    property string label: ""
    property string hint: ""
    default property alias control: slot.data
    width: parent ? parent.width : 0
    implicitHeight: root.rowHeight
    foreground: root.foreground
    accent: root.accent
    hasCursor: root.cursorActive && root.cursorRow === rowKey

    Txt {
      anchors.left: parent.left
      anchors.leftMargin: root.rowInset
      anchors.right: slot.left
      anchors.rightMargin: Style.space(8)
      anchors.verticalCenter: parent.verticalCenter
      text: row.label
    }
    Item {
      id: slot
      anchors.right: parent.right
      anchors.rightMargin: root.rowInset
      anchors.top: parent.top
      anchors.bottom: parent.bottom
      width: root.controlColumn
    }
    HoverHandler {
      id: rowHover
      onHoveredChanged: if (hovered) root.setCursor(row.rowKey)
    }
    PanelToolTip {
      visible: row.hint !== "" && rowHover.hovered && !root.dropdownOpen
      text: row.hint
      fontFamily: root.fontFamily
    }
  }

  // The row owns the click; the switch only shows the state.
  component SwitchRow: SettingRow {
    id: switchRow
    MouseArea {
      anchors.fill: parent
      cursorShape: Qt.PointingHandCursor
      onClicked: root.flip(switchRow.rowKey)
    }
    ToggleSwitch {
      anchors.right: parent.right
      anchors.verticalCenter: parent.verticalCenter
      checked: root.switchValue(switchRow.rowKey)
      interactive: false
      trackHeight: Style.space(20)
      foreground: root.foreground
      accent: root.accent
    }
  }

  component ChoiceRow: SettingRow {
    id: choice
    Segmented {
      anchors.left: parent.left
      anchors.right: parent.right
      anchors.verticalCenter: parent.verticalCenter
      options: root.rowOptions(choice.rowKey)
      value: root.rowValue(choice.rowKey)
      hasCursor: choice.hasCursor
      onPicked: function(v) { root.pick(choice.rowKey, v) }
      onChipHovered: root.setCursor(choice.rowKey)
    }
  }

  component DropdownRow: SettingRow {
    id: dropRow
    readonly property alias popupOpen: rowDropdown.popupOpen
    function toggle() { rowDropdown.toggle() }
    function close() { rowDropdown.close() }
    Component.onCompleted: root.registerRow(rowKey, dropRow)

    Dropdown {
      id: rowDropdown
      anchors.left: parent.left
      anchors.right: parent.right
      anchors.verticalCenter: parent.verticalCenter
      showLabel: false
      rowHeight: Style.space(26)
      popupRowHeight: Style.space(26)
      options: root.rowOptions(dropRow.rowKey)
      foreground: root.foreground
      background: root.solidBackground
      accent: root.accent
      fontFamily: root.fontFamily
      hasCursor: dropRow.hasCursor
      onHovered: function(h) { if (h) root.setCursor(dropRow.rowKey) }
      onChanged: function(v) { root.pick(dropRow.rowKey, v) }
      onPopupOpenChanged: {
        if (popupOpen) root.openDropdown = dropRow
        else {
          if (root.openDropdown === dropRow) root.openDropdown = null
          if (root.opened && panel.loadedContent) panel.loadedContent.forceActiveFocus()
        }
      }
      // Dropdown assigns `value` itself on select, which would break a plain binding.
      Binding { target: rowDropdown; property: "value"; value: root.rowValue(dropRow.rowKey) }
    }
  }

  // ---- Panel --------------------------------------------------------------------

  KeyboardPanel {
    id: panel
    anchorItem: button
    owner: root
    bar: root.bar
    open: root.opened
    focusTarget: panel.loadedContent
    contentWidth: root.panelWidth
    contentHeight: panel.fittedContentHeight(panel.loadedContentHeight, Style.space(840))

    content: PanelKeyCatcher {
      id: keyCatcher
      blocked: root.dropdownOpen
      implicitHeight: column.implicitHeight
      anchors.fill: parent
      onMoveRequested: function(dx, dy) {
        if (!root.cursorActive) { root.cursorActive = true; return }
        if (dy !== 0) root.moveCursor(dy)
        else if (dx !== 0) root.adjustCursor(dx)
      }
      onActivateRequested: if (root.cursorActive) root.activateCursor()
      onCloseRequested: root.close()
      onTabRequested: function(direction) { root.switchPanel(direction) }
      onTextKey: function(t) { if (t === "p" || t === "P") root.preview() }

      // A solid card: with blur off, a see-through panel lets text from the
      // windows below collide with its rows. Fills the card up to its border.
      Rectangle {
        readonly property real inset: panel.padding - Style.normalBorderWidth
        x: -inset
        y: -inset
        width: parent.width + inset * 2
        height: parent.height + inset * 2
        radius: Math.max(0, Style.cornerRadius - Style.normalBorderWidth)
        color: root.solidBackground
      }

      Flickable {
        id: flick
        anchors.fill: parent
        contentWidth: width
        contentHeight: column.implicitHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        interactive: contentHeight > height && !root.dropdownOpen
        ScrollBar.vertical: ScrollBar { policy: flick.interactive ? ScrollBar.AsNeeded : ScrollBar.AlwaysOff }

        Column {
          id: column
          width: flick.width
          spacing: Style.space(12)

          PanelHero {
            width: parent.width
            title: strings.t("title")
            meta: !root.loaded ? strings.t("unavailable")
              : !root.fxOn ? strings.t("meta.off")
              : strings.t("meta.effects").arg(strings.t("effect." + root.rowValue("open_effect"))).arg(strings.t("effect." + root.rowValue("close_effect")))
            foreground: root.foreground
            fontFamily: root.fontFamily
            iconOpacity: root.fxOn ? 1 : 0.5
            iconComponent: Component {
              Text {
                textFormat: Text.PlainText
                text: "\u{F0674}"
                color: root.foreground
                font.family: root.fontFamily
                font.pixelSize: Style.font.display
              }
            }
            trailingControl: Component {
              ToggleSwitch {
                visible: root.loaded
                checked: root.fxOn
                hasCursor: root.cursorActive && root.cursorRow === "enabled"
                foreground: root.foreground
                accent: root.accent
                onHovered: function(h) { if (h) root.setCursor("enabled") }
                onToggled: root.set("enabled", !root.fxOn)
              }
            }
          }

          Column {
            width: parent.width
            spacing: Style.space(12)
            visible: root.loaded
            opacity: root.fxOn ? 1 : 0.45
            Behavior on opacity { NumberAnimation { duration: Style.duration(180); easing.type: Easing.OutCubic } }

            PanelSeparator { foreground: root.foreground }

            Column {
              width: parent.width
              spacing: Style.space(2)
              SectionTitle { text: strings.t("section.windows") }
              DropdownRow { rowKey: "open_effect"; label: strings.t("row.open"); hint: strings.t("hint.open") }
              DropdownRow { rowKey: "close_effect"; label: strings.t("row.close"); hint: strings.t("hint.close") }
              DropdownRow { rowKey: "panel_effect"; visible: "panel_effect" in root.fx; label: strings.t("row.panels"); hint: strings.t("hint.panels") }
              ChoiceRow { rowKey: "speed"; label: strings.t("row.speed") }
            }

            PanelSeparator { foreground: root.foreground }

            Column {
              width: parent.width
              spacing: Style.space(2)
              SectionTitle { text: strings.t("section.motion") }
              ChoiceRow { rowKey: "wobble"; label: strings.t("row.wobbly"); hint: strings.t("hint.wobbly") }
              ChoiceRow { rowKey: "workspace_motion"; label: strings.t("row.workspace"); hint: strings.t("hint.workspace") }
            }

            PanelSeparator { foreground: root.foreground }

            Column {
              width: parent.width
              spacing: Style.space(4)
              SectionTitle { text: strings.t("section.desktop") }

              SwitchRow { rowKey: "follow_weather"; visible: "follow_weather" in root.fx; label: strings.t("row.follow_weather"); hint: strings.t("hint.follow_weather") }
              DropdownRow { rowKey: "weather_preview"; visible: root.followWeather; label: strings.t("row.weather_preview"); hint: strings.t("hint.weather_preview") }
              Txt {
                visible: root.followWeather && root.weatherSummary !== ""
                width: parent.width - root.rowInset * 2
                x: root.rowInset
                font.pixelSize: Style.font.bodySmall
                opacity: 0.72
                text: root.weatherSummary
              }

              DropdownRow { rowKey: "desktop"; label: strings.t("row.scene"); hint: strings.t("hint.scene") }

              Column {
                width: parent.width
                spacing: Style.space(2)
                visible: !root.followWeather && root.desktop !== "off"
                DropdownRow { rowKey: "snow_amount"; visible: root.desktop === "snow"; label: strings.t("row.amount") }
                ChoiceRow { rowKey: "snow_wind"; visible: root.desktop === "snow"; label: strings.t("row.wind") }
                ChoiceRow { rowKey: "snow_layer"; visible: root.desktop === "snow"; label: strings.t("row.layer") }
                DropdownRow { rowKey: "rain_amount"; visible: root.desktop === "rain"; label: strings.t("row.amount") }
                ChoiceRow { rowKey: "rain_layer"; visible: root.desktop === "rain"; label: strings.t("row.layer") }
                ChoiceRow { rowKey: "matrix_amount"; visible: root.desktop === "matrix"; label: strings.t("row.amount") }
                ChoiceRow { rowKey: "matrix_color"; visible: root.desktop === "matrix"; label: strings.t("row.color") }
                ChoiceRow { rowKey: "matrix_layer"; visible: root.desktop === "matrix"; label: strings.t("row.layer") }
                ChoiceRow { rowKey: "ambient_amount"; visible: root.weatherRows.indexOf("ambient_amount") >= 0; label: strings.t("row.amount") }
                ChoiceRow { rowKey: "ambient_color"; visible: root.weatherRows.indexOf("ambient_color") >= 0; label: strings.t("row.color") }
                ChoiceRow { rowKey: "ambient_layer"; visible: root.weatherRows.indexOf("ambient_layer") >= 0; label: strings.t("row.layer") }
              }
              SwitchRow { rowKey: "water"; visible: "water" in root.fx; label: strings.t("row.water"); hint: strings.t("hint.water") }
            }

            PanelSeparator { foreground: root.foreground; visible: "water" in root.fx }

            Column {
              width: parent.width
              spacing: Style.space(2)
              visible: "water" in root.fx
              SectionTitle { text: strings.t("section.pointer") }
              SwitchRow { rowKey: "sparkles"; label: strings.t("row.sparkles"); hint: strings.t("hint.sparkles") }
              SwitchRow { rowKey: "cursor_find"; label: strings.t("row.find"); hint: strings.t("hint.find") }
              SwitchRow { rowKey: "firepaint"; label: strings.t("row.firepaint"); hint: strings.t("hint.firepaint") }
            }

            PanelSeparator { foreground: root.foreground }

            Button {
              x: root.rowInset
              width: parent.width - root.rowInset * 2
              text: strings.t("preview")
              iconText: "\u{F040A}"
              bordered: true
              hasCursor: root.cursorActive && root.cursorRow === "preview"
              foreground: root.foreground
              background: root.background
              accent: root.accent
              fontFamily: root.fontFamily
              onClicked: root.preview()
              onHovered: function(h) { if (h) root.setCursor("preview") }
            }
          }
        }
      }
    }
  }
}
