#!/usr/bin/env python3
"""Generate a KiCad 10 schematic for the ESP32-S3 drowsiness detector.

The file is intentionally self-contained: every symbol used here is embedded in
the .kicad_sch, so it opens without a project-specific symbol library.  Render
it with:

    kicad-cli sch export svg -o output drowsy_schematic.kicad_sch
    kicad-cli sch export pdf -o output/drowsy_schematic.pdf drowsy_schematic.kicad_sch
"""
from __future__ import annotations

import uuid
from pathlib import Path

ROOT = uuid.uuid5(uuid.NAMESPACE_URL, "drowsy-schematic-root")
PROJECT = "drowsy_schematic"
HERE = Path(__file__).resolve().parent
GRID = 1.27


def g(value: float) -> float:
    """Snap a coordinate to KiCad's 50 mil connection grid."""
    return round(value / GRID) * GRID


def uid(key: str) -> str:
    return str(uuid.uuid5(uuid.NAMESPACE_URL, f"drowsy/{key}"))


def esc(value: str) -> str:
    return value.replace("\\", "\\\\").replace('"', '\\"')


def prop(name: str, value: str, x: float = 0, y: float = 0, hide: bool = False,
         justify: str | None = None, size: float = 1.27) -> str:
    eff = f'(effects (font (size {size} {size}))'
    if justify:
        eff += f' (justify {justify})'
    eff += ')'
    h = "\n\t\t\t(hide yes)" if hide else ""
    return (f'\t\t\t(property "{esc(name)}" "{esc(value)}"\n'
            f'\t\t\t\t(at {x} {y} 0){h}\n'
            f'\t\t\t\t{eff}\n'
            f'\t\t\t)')


def pin(number: str, name: str, x: float, y: float, angle: int,
        length: float = 2.54, kind: str = "passive",
        show_name: bool = True, show_number: bool = True,
        size: float = 1.27) -> str:
    name_hide = "" if show_name else "\n\t\t\t\t\t(hide yes)"
    number_hide = "" if show_number else "\n\t\t\t\t\t(hide yes)"
    return (f'\t\t\t\t(pin {kind} line\n'
            f'\t\t\t\t\t(at {x} {y} {angle})\n'
            f'\t\t\t\t\t(length {length})\n'
            f'\t\t\t\t\t(name "{esc(name)}"\n'
            f'\t\t\t\t\t\t(effects (font (size {size} {size})){name_hide})\n'
            f'\t\t\t\t\t)\n'
            f'\t\t\t\t\t(number "{esc(number)}"\n'
            f'\t\t\t\t\t\t(effects (font (size {size} {size})){number_hide})\n'
            f'\t\t\t\t\t)\n'
            f'\t\t\t\t)')


def lib_symbol(lib_id: str, ref: str, value: str, graphics: str, pins: list[str],
               footprint: str = "", datasheet: str = "", description: str = "",
               pin_names_offset: float = 1.016, power: bool = False,
               hide_numbers: bool = False, hide_names: bool = False) -> str:
    power_line = "\t\t\t(power global)\n" if power else ""
    numbers_line = "\t\t\t(pin_numbers hide)\n" if hide_numbers else ""
    names_hide = " (hide yes)" if hide_names else ""
    return (f'\t\t(symbol "{esc(lib_id)}"\n'
            f'{power_line}'
            f'{numbers_line}'
            f'\t\t\t(pin_names (offset {pin_names_offset}){names_hide})\n'
            f'\t\t\t(exclude_from_sim no)\n'
            f'\t\t\t(in_bom yes)\n'
            f'\t\t\t(on_board yes)\n'
            f'\t\t\t(duplicate_pin_numbers_are_jumpers no)\n'
            f'{prop("Reference", ref, 0, 2.54, justify="left")}\n'
            f'{prop("Value", value, 0, -2.54, justify="left")}\n'
            f'{prop("Footprint", footprint, 0, 0, hide=True)}\n'
            f'{prop("Datasheet", datasheet, 0, 0, hide=True)}\n'
            f'{prop("Description", description, 0, 0, hide=True)}\n'
            f'\t\t\t(symbol "{esc(lib_id.split(":")[-1])}_0_1"\n'
            f'{graphics}\n'
            f'\t\t\t)\n'
            f'\t\t\t(symbol "{esc(lib_id.split(":")[-1])}_1_1"\n'
            + "\n".join(pins) + "\n"
            f'\t\t\t)\n'
            f'\t\t)')


def rectangle(x1: float, y1: float, x2: float, y2: float, fill: str = "background") -> str:
    return (f'\t\t\t\t(rectangle\n'
            f'\t\t\t\t\t(start {x1} {y1})\n'
            f'\t\t\t\t\t(end {x2} {y2})\n'
            f'\t\t\t\t\t(stroke (width 0.254) (type default))\n'
            f'\t\t\t\t\t(fill (type {fill}))\n'
            f'\t\t\t\t)')


def polyline(points: list[tuple[float, float]], width: float = 0.254,
             fill: str = "none") -> str:
    pts = " ".join(f"(xy {x} {y})" for x, y in points)
    return (f'\t\t\t\t(polyline\n'
            f'\t\t\t\t\t(pts {pts})\n'
            f'\t\t\t\t\t(stroke (width {width}) (type default))\n'
            f'\t\t\t\t\t(fill (type {fill}))\n'
            f'\t\t\t\t)')


def circle(cx: float, cy: float, r: float, width: float = 0.254) -> str:
    return (f'\t\t\t\t(circle\n'
            f'\t\t\t\t\t(center {cx} {cy})\n'
            f'\t\t\t\t\t(radius {r})\n'
            f'\t\t\t\t\t(stroke (width {width}) (type default))\n'
            f'\t\t\t\t\t(fill (type none))\n'
            f'\t\t\t\t)')


def place(lib_id: str, ref: str, value: str, x: float, y: float,
          pin_numbers: list[str], footprint: str = "", datasheet: str = "",
          description: str = "", ref_dx: float = 0, ref_dy: float = -5,
          val_dx: float = 0, val_dy: float = 5, hide_value: bool = False) -> str:
    x, y = g(x), g(y)
    pin_lines = "\n".join(
        f'\t\t(pin "{esc(n)}" (uuid "{uid(ref + "/pin/" + n)}"))'
        for n in pin_numbers
    )
    val_hide = "\n\t\t\t(hide yes)" if hide_value else ""
    return (f'\t(symbol\n'
            f'\t\t(lib_id "{esc(lib_id)}")\n'
            f'\t\t(at {x} {y} 0)\n'
            f'\t\t(unit 1)\n'
            f'\t\t(exclude_from_sim no)\n'
            f'\t\t(in_bom yes)\n'
            f'\t\t(on_board yes)\n'
            f'\t\t(dnp no)\n'
            f'\t\t(uuid "{uid("sym/" + ref)}")\n'
            f'{prop("Reference", ref, x + ref_dx, y + ref_dy, justify="left")}\n'
            f'{prop("Value", value, x + val_dx, y + val_dy, hide=hide_value, justify="left")}\n'
            f'{prop("Footprint", footprint, x, y, hide=True)}\n'
            f'{prop("Datasheet", datasheet, x, y, hide=True)}\n'
            f'{prop("Description", description, x, y, hide=True)}\n'
            f'{pin_lines}\n'
            f'\t\t(instances\n'
            f'\t\t\t(project "{PROJECT}"\n'
            f'\t\t\t\t(path "/{ROOT}"\n'
            f'\t\t\t\t\t(reference "{esc(ref)}")\n'
            f'\t\t\t\t\t(unit 1)\n'
            f'\t\t\t\t)\n'
            f'\t\t\t)\n'
            f'\t\t)\n'
            f'\t)')


def wire(x1: float, y1: float, x2: float, y2: float) -> str:
    x1, y1, x2, y2 = g(x1), g(y1), g(x2), g(y2)
    return (f'\t(wire\n'
            f'\t\t(pts (xy {x1} {y1}) (xy {x2} {y2}))\n'
            f'\t\t(stroke (width 0) (type default))\n'
            f'\t\t(uuid "{uid(f"wire/{x1}/{y1}/{x2}/{y2}")}")\n'
            f'\t)')


def label(text: str, x: float, y: float, justify: str = "left",
          angle: int = 0, size: float = 1.27) -> str:
    x, y = g(x), g(y)
    return (f'\t(label "{esc(text)}"\n'
            f'\t\t(at {x} {y} {angle})\n'
            f'\t\t(effects (font (size {size} {size})) (justify {justify}))\n'
            f'\t\t(uuid "{uid(f"label/{text}/{x}/{y}")}")\n'
            f'\t)')


def glabel(text: str, x: float, y: float, justify: str = "left",
           shape: str = "bidirectional", angle: int = 0) -> str:
    x, y = g(x), g(y)
    return (f'\t(global_label "{esc(text)}"\n'
            f'\t\t(shape {shape})\n'
            f'\t\t(at {x} {y} {angle})\n'
            f'\t\t(effects (font (size 1.27 1.27)) (justify {justify}))\n'
            f'\t\t(uuid "{uid(f"glabel/{text}/{x}/{y}")}")\n'
            f'\t)')


def no_connect(x: float, y: float) -> str:
    x, y = g(x), g(y)
    return (f'\t(no_connect\n'
            f'\t\t(at {x} {y})\n'
            f'\t\t(uuid "{uid(f"nc/{x}/{y}")}")\n'
            f'\t)')


def text(value: str, x: float, y: float, size: float = 1.27,
         bold: bool = False, justify: str = "left") -> str:
    bold_line = "\n\t\t\t\t(bold yes)" if bold else ""
    return (f'\t(text "{esc(value)}"\n'
            f'\t\t(exclude_from_sim no)\n'
            f'\t\t(at {x} {y} 0)\n'
            f'\t\t(effects (font (size {size} {size}){bold_line}) (justify {justify}))\n'
            f'\t\t(uuid "{uid(f"text/{value}/{x}/{y}")}")\n'
            f'\t)')


# ---------------------------------------------------------------------------
# Embedded symbols
# ---------------------------------------------------------------------------
ESP_LEFT = [
    ("1", "GND"), ("2", "3V3"), ("3", "EN"), ("4", "IO4"), ("5", "IO5"),
    ("6", "IO6"), ("7", "IO7"), ("8", "IO15"), ("9", "IO16"), ("10", "IO17"),
    ("11", "IO18"), ("12", "IO8"), ("13", "IO19"), ("14", "IO20"),
    ("15", "IO3"), ("16", "IO46"), ("17", "IO9"), ("18", "IO10"),
    ("19", "IO11"), ("20", "IO12"), ("21", "IO13"),
]
ESP_RIGHT = [
    ("22", "IO14"), ("23", "IO21"), ("24", "IO47"), ("25", "IO48"),
    ("26", "IO45"), ("27", "IO0"), ("28", "IO35"), ("29", "IO36"),
    ("30", "IO37"), ("31", "IO38"), ("32", "IO39"), ("33", "IO40"),
    ("34", "IO41"), ("35", "IO42"), ("36", "RXD0"), ("37", "TXD0"),
    ("38", "IO2"), ("39", "IO1"), ("40", "GND"), ("41", "GND"),
]

esp_pins = []
for i, (num, name) in enumerate(ESP_LEFT):
    esp_pins.append(pin(num, name, -17.78, 25.4 - i * 2.54, 0,
                        kind="power_in" if name in ("GND", "3V3") else "bidirectional"))
for i, (num, name) in enumerate(ESP_RIGHT):
    esp_pins.append(pin(num, name, 17.78, 24.13 - i * 2.54, 180,
                        kind="power_in" if name == "GND" else "bidirectional"))

CAM_LEFT = [
    ("1", "3V3"), ("2", "GND"), ("3", "SIOD"), ("4", "SIOC"),
    ("5", "VSYNC"), ("6", "HREF"), ("7", "PCLK"), ("8", "XCLK"), ("9", "RESET"),
]
CAM_RIGHT = [
    ("10", "PWDN"), ("11", "D7"), ("12", "D6"), ("13", "D5"),
    ("14", "D4"), ("15", "D3"), ("16", "D2"), ("17", "D1"), ("18", "D0"),
]

cam_pins = []
for i, (num, name) in enumerate(CAM_LEFT):
    cam_pins.append(pin(num, name, -17.78, 10.16 - i * 2.54, 0,
                        kind="power_in" if name in ("3V3", "GND") else "bidirectional"))
for i, (num, name) in enumerate(CAM_RIGHT):
    cam_pins.append(pin(num, name, 17.78, 10.16 - i * 2.54, 180,
                        kind="power_in" if name == "GND" else "bidirectional"))

LIB = []
LIB.append(lib_symbol(
    "Drowsy:ESP32-S3-WROOM-1", "U", "ESP32-S3-WROOM-1",
    rectangle(-15.24, 27.94, 15.24, -27.94), esp_pins,
    footprint="RF_Module:ESP32-S3-WROOM-1",
    datasheet="https://www.espressif.com/sites/default/files/documentation/esp32-s3-wroom-1_wroom-1u_datasheet_en.pdf",
    description="ESP32-S3 Wi-Fi/BLE module, 16 MB flash, 8 MB PSRAM, DVP camera interface",
))
LIB.append(lib_symbol(
    "Drowsy:OV5640_DVP", "J", "OV5640 DVP",
    rectangle(-15.24, 13.97, 15.24, -13.97), cam_pins,
    footprint="Connector_Generic:Conn_01x18",
    datasheet="https://www.ovt.com/products/ov5640/",
    description="OV5640 5 MP camera module, 8-bit DVP + SCCB, JPEG output",
))
LIB.append(lib_symbol(
    "Drowsy:R_H", "R", "R",
    rectangle(-2.54, 1.016, 2.54, -1.016),
    [pin("1", "~", -5.08, 0, 0, show_name=False, show_number=False),
     pin("2", "~", 5.08, 0, 180, show_name=False, show_number=False)],
    footprint="Resistor_SMD:R_0603_1608Metric", description="Resistor, horizontal",
    hide_numbers=True, hide_names=True,
))
LIB.append(lib_symbol(
    "Drowsy:R_V", "R", "R",
    rectangle(-1.016, 2.54, 1.016, -2.54),
    [pin("1", "~", 0, 5.08, 270, show_name=False, show_number=False),
     pin("2", "~", 0, -5.08, 90, show_name=False, show_number=False)],
    footprint="Resistor_SMD:R_0603_1608Metric", description="Resistor, vertical",
    hide_numbers=True, hide_names=True,
))
LIB.append(lib_symbol(
    "Drowsy:C_V", "C", "C",
    "\n".join([
        polyline([(-2.54, 0.762), (2.54, 0.762)]),
        polyline([(-2.54, -0.762), (2.54, -0.762)]),
    ]),
    [pin("1", "~", 0, 5.08, 270, show_name=False, show_number=False),
     pin("2", "~", 0, -5.08, 90, show_name=False, show_number=False)],
    footprint="Capacitor_SMD:C_0603_1608Metric", description="Capacitor, vertical",
    hide_numbers=True, hide_names=True,
))
LIB.append(lib_symbol(
    "Drowsy:LED_H", "D", "LED",
    "\n".join([
        polyline([(-2.54, -2.54), (-2.54, 2.54), (2.54, 0), (-2.54, -2.54)]),
        polyline([(2.54, -2.54), (2.54, 2.54)]),
        polyline([(3.81, 2.54), (5.08, 3.81)]),
        polyline([(2.54, 3.81), (3.81, 5.08)]),
    ]),
    [pin("1", "A", -5.08, 0, 0, show_name=False, show_number=False),
     pin("2", "K", 5.08, 0, 180, show_name=False, show_number=False)],
    footprint="LED_SMD:LED_0603_1608Metric", description="LED, anode left, cathode right",
    hide_numbers=True,
))
LIB.append(lib_symbol(
    "Drowsy:Buzzer_H", "BZ", "Buzzer",
    circle(0, 0, 3.81),
    [pin("1", "+", -6.35, 0, 0, length=2.54, show_number=False),
     pin("2", "-", 6.35, 0, 180, length=2.54, show_number=False)],
    footprint="Buzzer_Beeper:Buzzer_12x9.5RM7.6",
    description="Active buzzer, positive left, negative right",
    hide_numbers=True,
))
LIB.append(lib_symbol(
    "Drowsy:SW_H", "SW", "SW_Push",
    "\n".join([
        circle(-2.54, 0, 0.508, width=0.1524),
        circle(2.54, 0, 0.508, width=0.1524),
        polyline([(-2.54, 0.508), (2.54, 1.778)]),
        polyline([(0, 1.27), (0, 2.54)]),
    ]),
    [pin("1", "1", -6.35, 0, 0, show_name=False),
     pin("2", "2", 6.35, 0, 180, show_name=False)],
    footprint="Button_Switch_SMD:SW_SPST_PTS645",
    description="Push button, normally open",
    hide_numbers=True, hide_names=True,
))
LIB.append(lib_symbol(
    "Drowsy:LDO_AMS1117", "U", "AMS1117-3.3",
    rectangle(-5.08, 5.08, 5.08, -5.08),
    [pin("3", "IN", -7.62, 0, 0, kind="power_in"),
     pin("2", "OUT", 7.62, 0, 180, kind="power_out"),
     pin("1", "GND", 0, -7.62, 90, kind="power_in")],
    footprint="Package_TO_SOT_SMD:SOT-223-3_TabPin2",
    description="3.3 V 1 A low-dropout linear regulator",
    hide_numbers=True,
))
LIB.append(lib_symbol(
    "Drowsy:Conn_01x02", "J", "Conn_01x02",
    rectangle(-5.08, 5.08, 5.08, -5.08),
    [pin("1", "5V", -7.62, 2.54, 0, kind="power_in"),
     pin("2", "GND", -7.62, -2.54, 0, kind="power_in")],
    footprint="Connector_Generic:Conn_01x02", description="2-pin power input",
    hide_numbers=True,
))
LIB.append(lib_symbol(
    "Drowsy:Conn_01x06", "J", "Conn_01x06",
    rectangle(-7.62, 10.16, 7.62, -10.16),
    [pin(str(i + 1), name, -10.16, 6.35 - i * 2.54, 0)
     for i, name in enumerate(["3V3", "GND", "RXD", "TXD", "EN", "BOOT"])],
    footprint="Connector_Generic:Conn_01x06", description="USB-UART programming header",
    hide_numbers=True,
))

# ---------------------------------------------------------------------------
# Placement and wiring
# ---------------------------------------------------------------------------
items: list[str] = []

# U1: ESP32-S3 module.
u1x, u1y = 165.0, 175.0
items.append(place(
    "Drowsy:ESP32-S3-WROOM-1", "U1", "ESP32-S3-WROOM-1", u1x, u1y,
    [n for n, _ in ESP_LEFT] + [n for n, _ in ESP_RIGHT],
    footprint="RF_Module:ESP32-S3-WROOM-1",
    datasheet="https://www.espressif.com/sites/default/files/documentation/esp32-s3-wroom-1_wroom-1u_datasheet_en.pdf",
    description="ESP32-S3 Wi-Fi/BLE module, 16 MB flash, 8 MB PSRAM, DVP camera interface",
    ref_dx=0, ref_dy=-31.5, val_dx=0, val_dy=31.5,
))

# U1 left pin nets.
left_nets = {
    "1": "GND", "2": "+3V3", "3": "EN", "4": "SIOD", "5": "SIOC",
    "6": "VSYNC", "7": "HREF", "8": "XCLK", "9": "D7", "10": "D6",
    "11": "D5", "12": "D2", "17": "D1", "18": "D3", "19": "D0",
    "20": "D4", "21": "PCLK",
}
left_nc = {"13", "14", "15", "16"}
for i, (num, _) in enumerate(ESP_LEFT):
    px, py = u1x - 17.78, u1y - (25.4 - i * 2.54)
    if num in left_nc:
        items.append(no_connect(px, py))
        continue
    net = left_nets[num]
    items.append(wire(px, py, px - 5.08, py))
    if net in ("+3V3", "GND"):
        items.append(glabel(net, px - 5.08, py, justify="right"))
    else:
        items.append(label(net, px - 5.08, py, justify="right"))

# U1 right pin nets.
right_nets = {
    "22": "BTN_ACK", "23": "BUZZER", "24": "LED_RED", "25": "LED_GREEN",
    "27": "BOOT", "36": "UART_RXD0", "37": "UART_TXD0",
    "40": "GND", "41": "GND",
}
right_nc = {"26", "28", "29", "30", "31", "32", "33", "34", "35", "38", "39"}
for i, (num, _) in enumerate(ESP_RIGHT):
    px, py = u1x + 17.78, u1y - (24.13 - i * 2.54)
    if num in right_nc:
        items.append(no_connect(px, py))
        continue
    net = right_nets[num]
    items.append(wire(px, py, px + 5.08, py))
    if net in ("+3V3", "GND"):
        items.append(glabel(net, px + 5.08, py, justify="left"))
    else:
        items.append(label(net, px + 5.08, py, justify="left"))

# Camera module.
j1x, j1y = 58.0, 195.0
items.append(place(
    "Drowsy:OV5640_DVP", "J1", "OV5640 DVP", j1x, j1y,
    [n for n, _ in CAM_LEFT] + [n for n, _ in CAM_RIGHT],
    footprint="Connector_Generic:Conn_01x18", description="OV5640 5 MP camera module, 8-bit DVP + SCCB",
    ref_dx=-15.24, ref_dy=-17.78, val_dx=-15.24, val_dy=17.78,
))
cam_left_nets = {
    "1": "+3V3", "2": "GND", "3": "SIOD", "4": "SIOC", "5": "VSYNC",
    "6": "HREF", "7": "PCLK", "8": "XCLK", "9": "+3V3",
}
cam_right_nets = {
    "10": "GND", "11": "D7", "12": "D6", "13": "D5", "14": "D4",
    "15": "D3", "16": "D2", "17": "D1", "18": "D0",
}
for i, (num, _) in enumerate(CAM_LEFT):
    px, py = j1x - 17.78, j1y - (10.16 - i * 2.54)
    net = cam_left_nets[num]
    items.append(wire(px, py, px - 5.08, py))
    if net in ("+3V3", "GND"):
        items.append(glabel(net, px - 5.08, py, justify="right"))
    else:
        items.append(label(net, px - 5.08, py, justify="right"))
for i, (num, _) in enumerate(CAM_RIGHT):
    px, py = j1x + 17.78, j1y - (10.16 - i * 2.54)
    net = cam_right_nets[num]
    items.append(wire(px, py, px + 5.08, py))
    if net in ("+3V3", "GND"):
        items.append(glabel(net, px + 5.08, py, justify="left"))
    else:
        items.append(label(net, px + 5.08, py, justify="left"))

# Power input and 3.3 V regulator.
j3x, j3y = 32.0, 55.0
items.append(place(
    "Drowsy:Conn_01x02", "J3", "USB 5V", j3x, j3y, ["1", "2"],
    footprint="Connector_Generic:Conn_01x02", description="5 V USB power input",
    ref_dx=-5.08, ref_dy=-7.62, val_dx=-5.08, val_dy=7.62,
))
for i, net in enumerate(["+5V", "GND"]):
    px, py = j3x - 7.62, j3y - (2.54 - i * 5.08)
    items.append(wire(px, py, px - 5.08, py))
    items.append(glabel(net, px - 5.08, py, justify="right"))

u2x, u2y = 70.0, 55.0
items.append(place(
    "Drowsy:LDO_AMS1117", "U2", "AMS1117-3.3", u2x, u2y, ["1", "2", "3"],
    footprint="Package_TO_SOT_SMD:SOT-223-3_TabPin2", description="3.3 V 1 A LDO",
    ref_dx=-5.08, ref_dy=-7.62, val_dx=-5.08, val_dy=7.62,
))
items.append(wire(u2x - 7.62, u2y, u2x - 12.7, u2y))
items.append(glabel("+5V", u2x - 12.7, u2y, justify="right"))
items.append(wire(u2x + 7.62, u2y, u2x + 12.7, u2y))
items.append(glabel("+3V3", u2x + 12.7, u2y, justify="left"))
items.append(wire(u2x, u2y + 7.62, u2x, u2y + 12.7))
items.append(glabel("GND", u2x, u2y + 12.7, justify="left"))

# Bulk + decoupling capacitors.
for cx, net in [(100.0, "+5V"), (115.0, "+3V3"), (130.0, "+3V3")]:
    cy = 45.0
    items.append(place(
        "Drowsy:C_V", f"C{len([x for x in items if 'Drowsy:C_V' in x]) + 1}",
        "10uF" if cx < 120 else "100nF", cx, cy, ["1", "2"],
        footprint="Capacitor_SMD:C_0603_1608Metric", description="Decoupling capacitor",
        ref_dx=2.54, ref_dy=-4.5, val_dx=2.54, val_dy=4.5,
    ))
    items.append(wire(cx, cy - 5.08, cx, cy - 10.16))
    items.append(glabel(net, cx, cy - 10.16, justify="left"))
    items.append(wire(cx, cy + 5.08, cx, cy + 10.16))
    items.append(glabel("GND", cx, cy + 10.16, justify="left"))

# EN pull-up and filter.
items.append(place(
    "Drowsy:R_V", "R4", "10k", 205.0, 128.0, ["1", "2"],
    footprint="Resistor_SMD:R_0603_1608Metric", description="EN pull-up",
    ref_dx=2.54, ref_dy=-4.5, val_dx=2.54, val_dy=4.5,
))
items.append(wire(205.0, 122.92, 205.0, 117.84))
items.append(glabel("+3V3", 205.0, 117.84, justify="left"))
items.append(wire(205.0, 133.08, 205.0, 138.16))
items.append(label("EN", 205.0, 138.16, justify="left"))
items.append(place(
    "Drowsy:C_V", "C4", "100nF", 220.0, 128.0, ["1", "2"],
    footprint="Capacitor_SMD:C_0603_1608Metric", description="EN filter capacitor",
    ref_dx=2.54, ref_dy=-4.5, val_dx=2.54, val_dy=4.5,
))
items.append(wire(220.0, 122.92, 220.0, 117.84))
items.append(label("EN", 220.0, 117.84, justify="left"))
items.append(wire(220.0, 133.08, 220.0, 138.16))
items.append(glabel("GND", 220.0, 138.16, justify="left"))

# USB-UART / programming header.
j2x, j2y = 55.0, 115.0
items.append(place(
    "Drowsy:Conn_01x06", "J2", "CH343 UART", j2x, j2y, ["1", "2", "3", "4", "5", "6"],
    footprint="Connector_Generic:Conn_01x06", description="USB-UART programming header (CH343 on devkit)",
    ref_dx=-7.62, ref_dy=-13.0, val_dx=-7.62, val_dy=13.0,
))
uart_nets = ["+3V3", "GND", "UART_TXD0", "UART_RXD0", "EN", "BOOT"]
for i, net in enumerate(uart_nets):
    px, py = j2x - 10.16, j2y - (6.35 - i * 2.54)
    items.append(wire(px, py, px - 5.08, py))
    if net in ("+3V3", "GND"):
        items.append(glabel(net, px - 5.08, py, justify="right"))
    else:
        items.append(label(net, px - 5.08, py, justify="right"))

# Buzzer.
bz_x, bz_y = 330.0, 60.0
items.append(place(
    "Drowsy:Buzzer_H", "BZ1", "Active 3.3V", bz_x, bz_y, ["1", "2"],
    footprint="Buzzer_Beeper:Buzzer_12x9.5RM7.6", description="Active buzzer",
    ref_dx=-4.0, ref_dy=-7.0, val_dx=-4.0, val_dy=7.0,
))
items.append(wire(bz_x - 6.35, bz_y, bz_x - 12.7, bz_y))
items.append(label("BUZZER", bz_x - 12.7, bz_y, justify="right"))
items.append(wire(bz_x + 6.35, bz_y, bz_x + 12.7, bz_y))
items.append(glabel("GND", bz_x + 12.7, bz_y, justify="left"))

# LEDs: GPIO -> 330R -> LED -> GND.
for idx, (net, ref_r, ref_d, y, label_txt) in enumerate([
    ("LED_RED", "R1", "D1", 100.0, "Đỏ"),
    ("LED_GREEN", "R2", "D2", 125.0, "Xanh"),
]):
    items.append(label(net, 285.0, y, justify="right"))
    items.append(place(
        "Drowsy:R_H", ref_r, "330R", 302.0, y, ["1", "2"],
        footprint="Resistor_SMD:R_0603_1608Metric", description="LED series resistor",
        ref_dx=-2.54, ref_dy=-4.0, val_dx=-2.54, val_dy=4.0,
    ))
    items.append(wire(285.0, y, 296.92, y))
    items.append(wire(307.08, y, 314.92, y))
    items.append(place(
        "Drowsy:LED_H", ref_d, label_txt, 320.0, y, ["1", "2"],
        footprint="LED_SMD:LED_0603_1608Metric", description="Status LED",
        ref_dx=-2.54, ref_dy=-4.0, val_dx=-2.54, val_dy=4.0,
    ))
    items.append(wire(325.08, y, 332.0, y))
    items.append(glabel("GND", 332.0, y, justify="left"))

# Push buttons.
for ref, net, y in [("SW1", "BTN_ACK", 155.0), ("SW2", "BOOT", 177.0)]:
    items.append(label(net, 305.0, y, justify="right"))
    items.append(place(
        "Drowsy:SW_H", ref, "SW_Push", 325.0, y, ["1", "2"],
        footprint="Button_Switch_SMD:SW_SPST_PTS645", description="Push button to GND",
        ref_dx=-5.08, ref_dy=-5.5, val_dx=-5.08, val_dy=5.5,
    ))
    items.append(wire(305.0, y, 318.65, y))
    items.append(wire(331.35, y, 340.0, y))
    items.append(glabel("GND", 340.0, y, justify="left"))

# ---------------------------------------------------------------------------
# Annotations
# ---------------------------------------------------------------------------
items.append(text("SƠ ĐỒ NGUYÊN LÝ HỆ THỐNG PHÁT HIỆN BUỒN NGỦ", 20, 18, size=3.2, bold=True))
items.append(text("ESP32-S3-N16R8  •  Camera OV5640 DVP 8 bit  •  Cảnh báo tại chỗ", 20, 25, size=1.8))
items.append(text("Nguồn 5 V USB → AMS1117-3.3", 25, 85, size=1.5, bold=True))
items.append(text("Cầu USB-UART CH343 (trên board phát triển)", 25, 140, size=1.5, bold=True))
items.append(text("Camera OV5640", 25, 225, size=1.5, bold=True))
items.append(text("ESP32-S3", 145, 225, size=1.5, bold=True))
items.append(text("Cảnh báo tại chỗ", 285, 35, size=1.5, bold=True))
items.append(text("Nút xác nhận", 300, 195, size=1.5, bold=True))
items.append(text("Tất cả tín hiệu logic 3,3 V; các khối nối chung GND.", 20, 242, size=1.35))
items.append(text("Còi tích cực mức cao; LED sáng khi GPIO = 1; nút kéo lên nội bộ, nhấn = 0.", 20, 247, size=1.35))
items.append(text("XCLK, SIOD, SIOC do ESP32-S3 phát; D0–D7, VSYNC, HREF, PCLK từ camera.", 20, 252, size=1.35))
items.append(text("RESET nối +3V3, PWDN nối GND: module không điều khiển hai chân này.", 20, 257, size=1.35))
items.append(text("IO35–IO42 dành cho flash/PSRAM trên module N16R8; IO19/IO20 là USB native, không dùng.", 20, 262, size=1.35))
items.append(text("Tên IOxx trên U1 tương ứng GPIOxx; chân 36/37 là RXD0/TXD0 của UART0.", 20, 267, size=1.35))
items.append(text("J2: TXD0 của ESP32 → RXD của CH343; RXD0 của ESP32 ← TXD của CH343.", 20, 272, size=1.35))
items.append(text("Các nhãn cùng tên được nối với nhau; đây là sơ đồ nguyên lý, không phải sơ đồ bố trí linh kiện.", 20, 277, size=1.35))

# ---------------------------------------------------------------------------
# Assemble file
# ---------------------------------------------------------------------------
body = f'''(kicad_sch
\t(version 20260306)
\t(generator "drowsy_gen")
\t(generator_version "1.0")
\t(uuid "{ROOT}")
\t(paper "A3")
\t(title_block
\t\t(title "Sơ đồ nguyên lý hệ thống phát hiện buồn ngủ ESP32-S3")
\t\t(date "2026-11-29")
\t\t(rev "1.0")
\t\t(company "BTL Điều khiển và ghép nối thiết bị ngoại vi")
\t\t(comment 1 "ESP32-S3-N16R8 + OV5640 DVP 8-bit")
\t)
\t(lib_symbols
{chr(10).join(LIB)}
\t)
{chr(10).join(items)}
\t(sheet_instances
\t\t(path "/" (page "1"))
\t)
\t(embedded_fonts no)
)
'''

out = HERE / "drowsy_schematic.kicad_sch"
out.write_text(body, encoding="utf-8")
print(out)
