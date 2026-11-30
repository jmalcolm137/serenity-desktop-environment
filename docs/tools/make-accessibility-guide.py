#!/usr/bin/env python3
# Regenerate docs/SDE-Accessibility-Guide.pdf from the accessibility docs.
#
# The guide is a committed artifact; this is its source. It needs ReportLab:
#   python3 -m venv /tmp/pdfvenv
#   /tmp/pdfvenv/bin/pip install reportlab
#   /tmp/pdfvenv/bin/python docs/tools/make-accessibility-guide.py
#
# DejaVu Sans is used for the body and DejaVu Sans Mono for the interface names;
# both are in the base image (fonts/TTF/DejaVuSans*.ttf).
from reportlab.lib.pagesizes import letter
from reportlab.lib.units import inch
from reportlab.lib import colors
from reportlab.lib.styles import ParagraphStyle, getSampleStyleSheet
from reportlab.lib.enums import TA_LEFT, TA_CENTER
from reportlab.pdfbase import pdfmetrics
from reportlab.pdfbase.ttfonts import TTFont
from reportlab.platypus import (BaseDocTemplate, PageTemplate, Frame, Paragraph,
                                Spacer, Table, TableStyle, PageBreak, NextPageTemplate,
                                KeepTogether, CondPageBreak)
from reportlab.pdfgen import canvas

import os
import sys

FONT = "/usr/share/fonts/TTF/DejaVuSans.ttf"
FONT_B = "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf"
FONT_M = "/usr/share/fonts/TTF/DejaVuSansMono.ttf"
FONT_MB = "/usr/share/fonts/TTF/DejaVuSansMono-Bold.ttf"
pdfmetrics.registerFont(TTFont("DejaVu", FONT))
pdfmetrics.registerFont(TTFont("DejaVu-Bold", FONT_B))
pdfmetrics.registerFont(TTFont("DejaVu-Mono", FONT_M))
pdfmetrics.registerFont(TTFont("DejaVu-MonoBold", FONT_MB))

NAVY = colors.HexColor("#0c2233")
NAVY2 = colors.HexColor("#123a5a")
TEAL = colors.HexColor("#1b8a9c")
TEAL_L = colors.HexColor("#6fd3df")
INK = colors.HexColor("#16212e")
MUTED = colors.HexColor("#51697a")
LINE = colors.HexColor("#d6e1e8")
BG = colors.HexColor("#f5f9fb")
CALLOUT = colors.HexColor("#eaf6f8")
WARN = colors.HexColor("#fff6e8")
WARN_L = colors.HexColor("#d98b1f")

styles = getSampleStyleSheet()
body = ParagraphStyle("body", parent=styles["BodyText"], fontName="DejaVu", fontSize=10.2,
                      leading=14.2, textColor=INK, spaceAfter=6)
small = ParagraphStyle("small", parent=body, fontSize=8.6, leading=11.5, textColor=MUTED)
h1 = ParagraphStyle("h1", parent=body, fontName="DejaVu-Bold", fontSize=20, leading=24,
                    textColor=NAVY2, spaceBefore=0, spaceAfter=6)
h2 = ParagraphStyle("h2", parent=body, fontName="DejaVu-Bold", fontSize=14.5, leading=18,
                    textColor=NAVY2, spaceBefore=14, spaceAfter=5)
h3 = ParagraphStyle("h3", parent=body, fontName="DejaVu-Bold", fontSize=11, leading=14,
                    textColor=colors.HexColor("#0e5f73"), spaceBefore=9, spaceAfter=3)
bullet = ParagraphStyle("bullet", parent=body, leftIndent=14, bulletIndent=2, spaceAfter=3)
code = ParagraphStyle("code", parent=body, fontName="DejaVu-Mono", fontSize=8.3, leading=11.5,
                      textColor=colors.HexColor("#0b3a4a"), backColor=colors.HexColor("#eef3f6"),
                      borderPadding=1, spaceAfter=3)
th = ParagraphStyle("th", parent=body, fontName="DejaVu-Bold", fontSize=8.8, leading=11,
                    textColor=colors.white, spaceAfter=0)
td = ParagraphStyle("td", parent=body, fontSize=8.8, leading=11.2, spaceAfter=0)
cover_title = ParagraphStyle("cover_title", parent=body, fontName="DejaVu-Bold", fontSize=30,
                             leading=35, textColor=colors.white, spaceAfter=8)
cover_sub = ParagraphStyle("cover_sub", parent=body, fontSize=12.5, leading=17,
                           textColor=colors.HexColor("#b9d7e2"))
cover_eyebrow = ParagraphStyle("eyebrow", parent=body, fontName="DejaVu-Bold", fontSize=8.6,
                               leading=11, textColor=TEAL_L, spaceAfter=18)
cover_meta = ParagraphStyle("meta", parent=body, fontSize=9, leading=12,
                            textColor=colors.HexColor("#9fc4d2"))
pillar_b = ParagraphStyle("pillar_b", parent=body, fontName="DejaVu-Bold", fontSize=8,
                          leading=10, textColor=TEAL_L, spaceAfter=2)
pillar_t = ParagraphStyle("pillar_t", parent=body, fontSize=8.6, leading=11.2,
                          textColor=colors.HexColor("#d7e9ef"))

def P(text, style=body):
    return Paragraph(text, style)

def bullets(items):
    return [Paragraph(t, bullet, bulletText="•") for t in items]

def table(rows, widths):
    data = []
    for i, row in enumerate(rows):
        data.append([Paragraph(c, th if i == 0 else td) for c in row])
    t = Table(data, colWidths=widths, repeatRows=1)
    t.setStyle(TableStyle([
        ("BACKGROUND", (0, 0), (-1, 0), NAVY2),
        ("TEXTCOLOR", (0, 0), (-1, 0), colors.white),
        ("VALIGN", (0, 0), (-1, -1), "TOP"),
        ("LEFTPADDING", (0, 0), (-1, -1), 6),
        ("RIGHTPADDING", (0, 0), (-1, -1), 6),
        ("TOPPADDING", (0, 0), (-1, -1), 4),
        ("BOTTOMPADDING", (0, 0), (-1, -1), 4),
        ("LINEBELOW", (0, 1), (-1, -1), 0.4, LINE),
        ("ROWBACKGROUNDS", (0, 1), (-1, -1), [colors.white, BG]),
    ]))
    return t

def callout(text, warn=False):
    t = Table([[Paragraph(text, body)]], colWidths=[6.4 * inch])
    t.setStyle(TableStyle([
        ("BACKGROUND", (0, 0), (-1, -1), WARN if warn else CALLOUT),
        ("LINEBEFORE", (0, 0), (0, -1), 3, WARN_L if warn else TEAL),
        ("LEFTPADDING", (0, 0), (-1, -1), 9),
        ("RIGHTPADDING", (0, 0), (-1, -1), 9),
        ("TOPPADDING", (0, 0), (-1, -1), 6),
        ("BOTTOMPADDING", (0, 0), (-1, -1), 6),
    ]))
    return t

def cover(canv, doc):
    canv.saveState()
    w, h = letter
    canv.setFillColor(NAVY)
    canv.rect(0, 0, w, h, stroke=0, fill=1)
    canv.setFillColor(TEAL_L)
    canv.rect(0.85 * inch, h - 1.05 * inch, 0.9 * inch, 0.035 * inch, stroke=0, fill=1)
    canv.setFont("DejaVu-Bold", 8.4)
    canv.setFillColor(TEAL_L)
    canv.drawString(0.85 * inch, h - 0.95 * inch, "SDE · ACCESSIBILITY & ASSISTIVE TECHNOLOGY GUIDE")

    canv.setFillColor(colors.white)
    canv.setFont("DejaVu-Bold", 30)
    canv.drawString(0.85 * inch, h - 1.85 * inch, "Serenity Desktop")
    canv.drawString(0.85 * inch, h - 2.30 * inch, "Environment")
    canv.setFont("DejaVu", 12.5)
    canv.setFillColor(colors.HexColor("#b9d7e2"))
    canv.drawString(0.85 * inch, h - 2.70 * inch, "Accessibility Overview: SDE, LibGUI & LibAccessibility")

    canv.setFillColor(TEAL_L)
    canv.rect(0.85 * inch, h - 3.0 * inch, 0.8 * inch, 0.035 * inch, stroke=0, fill=1)
    text = canv.beginText(0.85 * inch, h - 3.28 * inch)
    text.setFont("DejaVu", 10.5)
    text.setFillColor(colors.HexColor("#d7e9ef"))
    for line in [
        "A practical guide to the visual, motor and assistive-technology features",
        "of the desktop, and to the interfaces developers use to build accessible",
        "applications on Wayland and Linux.",
    ]:
        text.textLine(line)
    canv.drawText(text)

    pillars = [
        ("VISUAL", "High contrast, cursor highlight, fractional scaling and scalable fonts."),
        ("MAGNIFICATION", "Frame-paced region capture driven by the output commit."),
        ("MOTOR & KEYBOARD", "Sticky keys, key repeat, layout switching and input methods."),
        ("AT-SPI & WAYLAND KEYS", "Widget tree, Value/Selection/Text, and the compositor KeyboardMonitor."),
    ]
    x0 = 0.85 * inch
    y0 = h - 4.55 * inch
    bw = 2.55 * inch
    bh = 0.78 * inch
    for i, (title, text2) in enumerate(pillars):
        x = x0 + (i % 2) * (bw + 0.18 * inch)
        y = y0 - (i // 2) * (bh + 0.16 * inch)
        canv.setFillColor(colors.HexColor("#123a4d"))
        canv.setStrokeColor(colors.HexColor("#24566c"))
        canv.roundRect(x, y, bw, bh, 5, stroke=1, fill=1)
        canv.setFillColor(TEAL_L)
        canv.setFont("DejaVu-Bold", 7.6)
        canv.drawString(x + 9, y + bh - 16, title)
        canv.setFillColor(colors.HexColor("#d7e9ef"))
        canv.setFont("DejaVu", 8.1)
        t = canv.beginText(x + 9, y + bh - 29)
        t.setLeading(10.5)
        import textwrap
        for line in textwrap.wrap(text2, 42):
            t.textLine(line)
        canv.drawText(t)

    canv.setStrokeColor(colors.HexColor("#2c5266"))
    canv.setLineWidth(0.6)
    canv.line(0.85 * inch, 0.95 * inch, w - 0.85 * inch, 0.95 * inch)
    canv.setFont("DejaVu", 8.6)
    canv.setFillColor(colors.HexColor("#9fc4d2"))
    canv.drawString(0.85 * inch, 0.72 * inch,
                    "November 2026 edition · Milestone R5/R6 · for Linux · Wayland · LibGUI · LibAccessibility")
    canv.restoreState()

def body_page(canv, doc):
    canv.saveState()
    w, h = letter
    canv.setFillColor(NAVY2)
    canv.setFont("DejaVu-Bold", 7.4)
    canv.drawString(0.8 * inch, h - 0.52 * inch, "SERENITY DESKTOP ENVIRONMENT")
    canv.setFillColor(TEAL)
    canv.rect(0.8 * inch, h - 0.58 * inch, 2.3 * inch, 0.018 * inch, stroke=0, fill=1)
    canv.setFont("DejaVu", 7.6)
    canv.setFillColor(MUTED)
    canv.drawRightString(w - 0.8 * inch, h - 0.52 * inch, "Accessibility & LibGUI Guide")
    canv.setStrokeColor(LINE)
    canv.setLineWidth(0.5)
    canv.line(0.8 * inch, 0.72 * inch, w - 0.8 * inch, 0.72 * inch)
    canv.setFillColor(MUTED)
    canv.setFont("DejaVu", 7.6)
    canv.drawString(0.8 * inch, 0.52 * inch, "November 2026 · R5/R6")
    canv.drawRightString(w - 0.8 * inch, 0.52 * inch, "Page %d" % doc.page)
    canv.restoreState()

OUTPUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "SDE-Accessibility-Guide.pdf")
doc = BaseDocTemplate(OUTPUT, pagesize=letter,
                      leftMargin=0.8 * inch, rightMargin=0.8 * inch,
                      topMargin=0.78 * inch, bottomMargin=0.85 * inch,
                      title="Serenity Desktop Environment — Accessibility & LibGUI Guide",
                      subject="Overview of accessibility features in Serenity Desktop Environment, LibGUI, and LibAccessibility",
                      author="SDE project", creator="SDE documentation")
frame_cover = Frame(0, 0, letter[0], letter[1], id="cover")
frame_body = Frame(0.8 * inch, 0.85 * inch, letter[0] - 1.6 * inch, letter[1] - 1.63 * inch, id="body")
doc.addPageTemplates([
    PageTemplate(id="cover", frames=[frame_cover], onPage=cover),
    PageTemplate(id="body", frames=[frame_body], onPage=body_page),
])

story = []
story.append(NextPageTemplate("body"))
story.append(Spacer(1, 1))
story.append(PageBreak())

story.append(P("Accessibility at a glance", h1))
story.append(P("SDE owns both the Wayland compositor and the application toolkit bridge, so accessibility spans two layers. The compositor owns physical input, output scaling, window chrome and the final composited frame. LibGUI owns the widget tree: labels, focus, editable text and the semantics a screen reader needs."))

story.append(callout("<b>Two paths, one desktop.</b> The compositor provides visual and motor accommodations and the Wayland key/pointer bridge. LibGUI and LibAccessibility publish the application's widget semantics over AT-SPI. They meet at the session: the compositor draws the screen, LibGUI describes what is on it."))

story.append(P("1. Visual accommodations", h2))
story.append(P("High contrast", h3))
story.append(P("<b>[Accessibility] HighContrast</b> (default off) applies the Contrast palette to the compositor's own chrome and advertises it to every client through the host-settings channel, so the whole desktop follows. A theme change does not silently turn the mode off: the compositor reports the mismatch, restores the broker to what is actually applied and re-sends the host settings. <i>scripts/run-high-contrast-test.sh</i> covers both the inert control and the active case."))
story.append(P("Cursor highlight", h3))
story.append(P("<b>Super+H</b> toggles a cursor locator ring drawn above the scene. It helps users who lose the pointer on a large or high-DPI display; the compositor tracks the cursor and the overlay follows without a client round trip."))
story.append(P("Scaling and fonts", h3))
story.append(P("Outputs support integer and fractional scales from 0.5x to 4.0x. Compositor chrome is rendered at the output scale so it stays crisp, and the session-wide font broker lets applications change font size together. The installed tree uses the same theme, cursor and font resources as a normal SDE session."))

story.append(P("2. Frame-paced screen magnification", h2))
story.append(P("The SerenityOS <b>Magnifier</b> is a normal LibGUI application. It asks the compositor for a screen region through <i>serenity_window_manager.request_capture</i>, and the compositor answers from the next committed output frame using the presented <i>wlr_buffer</i>. That works for DMA-BUF and SHM alike, reads exactly what the user sees, and costs one refresh interval; the request also schedules a frame so a static screen still answers."))
story.append(P("The capture loop is the application's <i>GUI::DisplayLink</i>. LibWM arms one <i>wl_surface_frame</i> callback on the most recently presented window while a link is enabled, so the magnifier receives a callback every refresh. <i>scripts/run-magnifier-test.sh</i> asserts that the window maps, that more than one capture is served and that the capture is not empty."))

story.append(P("3. Motor and keyboard assistance", h2))
story.append(P("Sticky keys", h3))
story.append(P("<b>[Accessibility] StickyKeys</b> latches a modifier pressed and released on its own. Shift then <i>a</i> produces <i>A</i>; Ctrl then <i>c</i> is delivered as Ctrl-C. Two modifiers can be held together, and tapping the same modifier twice cancels the latch. The latch is applied where the compositor computes modifier masks, so xkb symbol lookup, <i>wl_keyboard.modifiers</i>, keybindings and InputCapture all see it."))
story.append(P("Keyboard navigation and input methods", h3))
story.append(P("LibGUI widgets are focusable and traversable with Tab and the arrow keys. The compositor implements the Wayland <i>text-input-v3</i> and <i>input-method-v2</i> protocols, so an on-screen keyboard or an input method can compose text for any client. Key repeat delay and rate, mouse-button swapping, natural scrolling and tap-to-click are configured per device in <i>input.ini</i>."))
story.append(callout("<b>Wayland constraint.</b> A client only receives keys typed into its own windows. Screen-reader keybindings therefore cannot work through the normal keyboard focus path; the compositor-side KeyboardMonitor in section 5 closes that gap.", warn=True))

story.append(P("4. The AT-SPI accessibility tree", h2))
story.append(P("The widget tree is published by <b>LibAccessibility</b>; LibGUI builds a platform-neutral snapshot and receives change notifications. The Linux backend publishes the tree on the AT-SPI bus discovered by <i>sde-accessibility.sh</i>, under a per-application bus name such as <i>org.a11y.atspi.App_1234</i>."))
story.append(P("Interfaces", h3))
story.append(table([
    ["Interface", "What it exposes"],
    ["Accessible", "Role, name, description, children, parent, application, state set and the list of implemented interfaces."],
    ["Component", "Screen extents, position, size, hit testing, layer and focus."],
    ["Action", "Named actions and DoAction for buttons, menu items and check boxes."],
    ["Value", "Current value, minimum, maximum, minimum increment and SetCurrentValue for sliders, scroll bars and progress bars."],
    ["Selection", "Selected children, SelectChild, IsChildSelected and ClearSelection. Used by tab widgets and list/tree/table rows."],
    ["Table", "Rows, columns, cell access and row/column selection for TableView and TreeView."],
    ["Text / EditableText", "Character counts, text and range queries, caret and selection, insert/delete and paste."],
    ["Event.Object", "StateChanged and TextChanged notifications, including focus."],
], [1.35 * inch, 5.05 * inch]))
story.append(P("Roles", h3))
story.append(P("Roles come from the widget class: button, check box, radio button, label, text, entry, combo box, slider, scroll bar, list, tree, table, page-tab list, panel, progress bar, frame and application. <i>class_name()</i> returns the unqualified C++ name (<i>\"Button\"</i>, <i>\"Label\"</i>, ...); the role table uses those names. Containers without a role are transparent: their children are spliced into the parent's child list, so the tree stays readable."))
story.append(P("Failure is normal", h3))
story.extend(bullets([
    "No accessibility bus: no server, no mirroring, no log spam.",
    "A D-Bus error on a query is returned as an AT-SPI error, never asserted on.",
    "The tree is bounded; a large list must not produce one node per row unless the AT asks.",
    "Queries are answered from a snapshot; nothing blocks the GUI thread.",
]))

story.append(P("5. Wayland keys and mouse review: the compositor's a11y manager", h2))
story.append(P("at-spi2-core asks the compositor for an input device through the session-bus name <b>org.freedesktop.a11y.Manager</b> at <b>/org/freedesktop/a11y/Manager</b>. SDE serves both interfaces that at-spi2-core builds the device from."))
story.append(table([
    ["Interface", "Methods / signals"],
    ["org.freedesktop.a11y.KeyboardMonitor", "GrabKeyboard, UngrabKeyboard, WatchKeyboard, UnwatchKeyboard, SetKeyGrabs(au modifiers, a(uu) keystrokes), directed KeyEvent(b released, u state, u keysym, u unichar, q keycode)."],
    ["org.freedesktop.a11y.PointerLocator", "QueryPointer() -&gt; (a{sv} app_data, d rel_x, d rel_y) and PointerPositionChanged."],
], [2.75 * inch, 3.65 * inch]))
story.append(P("Only the owner of the well-known name <i>org.gnome.Orca.KeyboardMonitor</i> may call the methods, which is the rule GNOME uses. Watched keys are reported and still delivered to the focused application. Grabbed keys are reported to the screen reader and are not delivered to the application or to the compositor's own shortcuts. The monitor stands aside while the session is locked, so an assistive technology cannot capture a password, and the virtual-terminal switch keys can never be grabbed, so a stopped screen reader cannot trap the user."))
story.append(callout("<b>Portability.</b> The compositor-side manager and the application-side AT-SPI transport both use the reference dbus-1 library (LibAccessibility through a small sd-bus-compatible shim), so the desktop does not add a libsystemd dependency and builds on a non-systemd host."))

story.append(P("6. Testing", h2))
story.append(table([
    ["Test", "What it proves"],
    ["run-sticky-keys-test.sh", "Latching, chording, cancellation and modifier delivery."],
    ["run-high-contrast-test.sh", "Compositor chrome and client theme follow the high-contrast mode."],
    ["run-magnifier-test.sh", "The magnifier maps and receives repeated non-empty captures."],
    ["run-atspi-test.sh", "Tree, roles, Component, Action, Value, Selection, Table, relations, Text/EditableText, StateChanged/NameChanged/TextChanged."],
    ["run-accessibility-env-test.sh", "AT-SPI bus discovery, address export and the no-bus / opt-out paths."],
    ["run-a11y-keyboard-monitor-test.sh", "A fake Orca on a private session bus: watching, grabbing, access control and QueryPointer."],
], [2.15 * inch, 4.25 * inch]))
story.append(P("All tests are headless and hermetic: private runtime directories, a private session bus where needed, and no dependency on a real screen reader or physical display."))

story.append(P("7. Implemented in this revision", h2))
story.extend(bullets([
    "<b>Table</b>: ListView, TreeView and TableView publish model-backed cells; Table exposes rows, columns, cell access and row/column selection.",
    "<b>List and table selection</b>: Selection now covers tab widgets and list/tree/table rows, with SelectChild, IsChildSelected and ClearSelection.",
    "<b>Relations and live regions</b>: adjacent label/input pairs are label-for / labelled-by, and NameChanged announces dynamic labels and buttons.",
    "<b>Non-systemd transport</b>: LibAccessibility's AT-SPI transport moved from sd-bus to dbus-1 through a small compatibility shim, matching the compositor manager.",
    "<b>Regression tests</b>: run-atspi-test.sh asserts Value, Selection, Table, relations and NameChanged; run-a11y-keyboard-monitor-test.sh covers the compositor half.",
]))
story.append(P("Future work", h3))
story.extend(bullets([
    "Hierarchical TreeView rows below the top level and Table column headers.",
    "Richer relations (controller-for, member-of) and an explicit live-region policy.",
    "A real Orca run against the session, beyond the fake-Orca headless test.",
]))

story.append(P("Appendix: role mapping", h2))
story.append(table([
    ["LibGUI widget", "AT-SPI role"],
    ["Button", "push button / toggle button"],
    ["CheckBox", "check box"],
    ["RadioButton", "radio button"],
    ["Label", "label"],
    ["TextEditor", "text"],
    ["TextBox / PasswordBox", "entry"],
    ["ComboBox", "combo box"],
    ["Slider", "slider"],
    ["Scrollbar", "scroll bar"],
    ["ListView / TreeView / TableView", "list / tree / table"],
    ["TabWidget", "page tab list"],
    ["Progressbar", "progress bar"],
    ["Frame / GroupBox", "frame / panel"],
], [2.15 * inch, 4.25 * inch]))
story.append(Spacer(1, 8))
story.append(P("Serenity Desktop Environment · Accessibility Guide · November 2026. This guide describes the implementation in <i>docs/29-accessibility.md</i> and <i>docs/30-at-spi.md</i>.", small))

doc.build(story)
print("built", OUTPUT)
