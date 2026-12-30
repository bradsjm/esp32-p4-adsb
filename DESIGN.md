# Design System Inspiration of ADS-B Receiver

This file describes the embedded web interface of the ADS-B receiver. The source of truth is `ui/style.css`. If this file and the stylesheet differ, follow the stylesheet and correct this file.

Color pairs are written as light / dark.

## 1. Visual Theme & Atmosphere

The interface is a calm instrument panel for one person and one radio. It answers three questions in order: is the receiver working, how well is it working, and what should I change? White or charcoal cards sit on a slightly darker canvas. Hairline borders do most of the separation, and shadows are almost invisible. Nothing decorates the page. If a shape has color, it carries a reading, a state or an action.

Typography is quiet and native. The page uses the system font of each device, at modest sizes, with bold numbers and regular labels. Tabular figures keep changing values from shifting. The largest text on the page is a live measurement, not a headline.

Color has strict jobs. Blue means "you can act here" or "you are here". Teal means "this is measured data". Green, amber and red describe state, always with a symbol and a word. Old readings lose their color and turn gray, so the page never presents the past as the present.

The page is served from a microcontroller and must work without internet access. This limits the design to one stylesheet, inline icons, no web fonts, no images and no component library.

**Key characteristics:**

- Cool gray canvas (`#EFF1F4` / `#0D0F12`) with flat cards (`#FFFFFF` / `#16191E`)
- One interactive blue, `#1F63E6`, for primary buttons, checked switches and links in light mode
- Separate data teal (`#09758D` / `#4CC3E0`) for charts, gauges and gain markers
- System font at a 15px base, with tabular figures on the whole page
- Compact type range: 12px to 28px, with 28px reserved for live rates
- 12px card corners, 8px control corners and 3px data tracks
- 1px translucent borders on every card, with a shadow of only `0 1px 2px`
- 44px minimum height for buttons, fields, list rows and disclosure headers
- Equal light and dark themes through `light-dark()`, following the system setting
- One motion effect: gain markers move in 150ms, and only when reduced motion is not requested

## 2. Color Palette & Roles

Use the CSS variables, not the hex values. Each variable resolves to the correct theme.

### Primary

- **Signal Blue** (`#1F63E6`, `--accent`): Primary button and checked switch background in both themes. Also the native `accent-color`.
- **On Accent** (`#FFFFFF`, `--on-accent`): Text on Signal Blue. Contrast is 5.27:1.
- **Canvas** (`#EFF1F4` / `#0D0F12`, `--canvas`): Page background.
- **Panel** (`#FFFFFF` / `#16191E`, `--panel`): Cards, navigation bar and the ring around chart markers.

### Interactive

- **Signal Blue Hover** (`#1A55C8`, `--accent-hover`): Primary button hover.
- **Accent Text** (`#1F63E6` / `#7AA7F5`, `--accent-text`): Links, focus outline, selected underline and disclosure hover.
- **Accent Fill** (`#EAF1FE` / `#1A2945`, `--accent-fill`): Opaque background of the current page and selected segment. The stylesheet mixes it from `#2F74F5` at 10% or 18%, so the dark value is rounded.
- **Selected Text** (`#174FAB` / `#AACAFF`, no variable): Text on Accent Fill.
- **Accent Soft** (`rgb(47 116 245 / .10)` / `rgb(47 116 245 / .18)`, `--accent-soft`): Logo tile background.

### Text hierarchy

- **Text** (`#1D1F23` / `#ECEDEF`, `--text`): Headings, values, button labels and chart reference marks.
- **Text Secondary** (`#4B5059` / `#B9BDC4`, `--text-2`): Paragraphs, labels, captions and inactive navigation.
- **Text Muted** (`#60666F` / `#8D939C`, `--text-3`): Old readings and their data graphics, stages that are off, field borders and switch-off tracks. It is the lightest gray permitted for text.
- **Disabled**: Keep the normal color and set opacity to `.55` for buttons or `.5` for switches.

### Surfaces and borders

- **Fill** (`#F3F5F8` / `#25282D`, `--fill`): Secondary buttons, fields, segmented controls and neutral advice.
- **Fill Hover** (`#EBEEF2` / `#2D3137`, `--fill-2`): Hover for secondary buttons and navigation.
- **Well** (`#EBEEF2` / `#101216`, `--well`): Recessed gauge tracks, chart plots and empty states.
- **Line** (`rgb(17 24 39 / .08)` / `rgb(255 255 255 / .08)`, `--line`): Card borders and row dividers.
- **Line Strong** (`rgb(17 24 39 / .14)` / `rgb(255 255 255 / .14)`, `--line-strong`): Button borders, statistic dividers, chart grids and signal path connectors.

### Status

Use the text variants for words and symbols. All of them have at least 4.7:1 contrast on both the panel and the canvas.

- **Success** (`#1B7A41` / `#5CC487`, `--ok-text`): Working stages, completed steps and saved settings.
- **Warning** (`#8A5A00` / `#E59A0B`, `--warn-text`): Retrying, delayed readings, unsaved changes and loud signals.
- **Error** (`#C4362C` / `#FF7B70`, `--bad-text`): Faults, failed steps, alerts and the restore button label.
- **Warning Soft** (`rgb(229 154 11 / .10)` / `rgb(229 154 11 / .16)`, `--warn-soft`): Background of warning links and loud-signal advice.

### Data

- **Data Teal** (`#09758D` / `#4CC3E0`, `--data`): Chart fills, trend lines, gauge fills, the actual gain marker and the "Moderate" strength segment. Do not use it for actions.
- **Weak segment**: `--text-3`. **Strong segment** and **extra broadcasts**: `--text`. Together with teal, these differ in lightness as well as hue.
- **Old readings**: The `.stale` class sets `--data` to `--text-3` for a whole page. Recorded history keeps its color.

### Shadows

- **Card Shadow** (`rgb(17 24 39 / .05)` / transparent, `--shadow-1`): Cards in light mode only.


## 3. Typography Rules

### Font family

- **Interface** (`--face`): `-apple-system, BlinkMacSystemFont, "SF Pro Text", "Inter", "Segoe UI", system-ui, Roboto, "Noto Sans", "PingFang SC", "Microsoft YaHei", sans-serif`
- **Loading**: No font files are downloaded, so there is no `font-display` strategy.
- **Numerals**: `font-variant-numeric: tabular-nums` on `body`.

### Hierarchy

"System" means the `--face` stack. All text uses normal letter spacing.

| Role | Font | Size | Weight | Line Height | Letter Spacing | Notes |
|------|------|------|--------|-------------|----------------|-------|
| Display reading | System | 28px | 700 | 1.5 | 0 | Live rates on Overview, 18px at 600px and below |
| Page heading (`h1`) | System | 24px | 700 | 1.5 | 0 | One per page, balanced wrapping |
| Reading | System | 21px | 700 | 1.5 | 0 | Statistics and firmware versions. Statistics use 18px at 600px and below |
| Section heading (`h2`) | System | 18px | 700 | 1.5 | 0 | Card titles, balanced wrapping |
| Device name | System | 18px | 700 | 1.5 | 0 | Page header |
| Field text | System | 16px | 400 | 1.5 | 0 | Inputs and selects. Prevents automatic zoom in iOS Safari |
| Sub-heading (`h3`) | System | 15px | 700 | 1.5 | 0 | A group inside a card |
| Body | System | 15px | 400 | 1.5 | 0 | Paragraphs and labels |
| Button | System | 15px | 600 | 1.5 | 0 | Sentence case, names the action |
| Row value (`dd`) | System | 15px | 600 | 1.5 | 0 | Right-aligned |
| Status line | System | 15px | 600 | 1.5 | 0 | Its reading age uses 14px at 400 |
| Navigation | System | 14px | 400 | 1.5 | 0 | Current page uses 700. 13px at 600px, 12px at 380px |
| Caption (`small`) | System | 14px | 400 | 1.5 | 0 | Units, hints and disclosure summaries |
| Micro | System | 13px | 400 | 1.2 | 0 | Axis labels, scale ends and chart titles |

### Principles

- Use weight and color to rank information before you use size.
- Put the label in regular secondary text and the value in bold primary text.
- Place units beside the number in `small`, for example **204.1** /s.
- Use sentence case everywhere. Keep names such as Wi-Fi, Beast and DF17 as written.

## 4. Component Stylings

### Buttons

All buttons have a minimum height of 44px, `8px 12px` padding, an 8px radius, a 6px icon gap and weight 600.

| Variant | Background | Text | Border | Hover |
|---------|------------|------|--------|-------|
| Primary (`.primary`) | `--accent` | `--on-accent` | 1px `--line-strong` | `--accent-hover` |
| Secondary (default) | `--fill` | `--text` | 1px `--line-strong` | `--fill-2` |
| Destructive (`.danger`) | `--fill` | `--bad-text` | 1px `--line-strong` | `--fill-2` |
| Segment (`.seg button`) | Transparent | `--text` | None | `--fill-2` |

- **Focus**: 2px solid `--accent-text` outline with a 2px offset, on keyboard focus.
- **Disabled**: `.55` opacity, default cursor and no hover change.
- **Active**: No separate pressed style is defined.
- **Hover**: Applies only on devices that support hover.
- **Icon button** (`.pause`): 44px wide with no padding. It needs an `aria-label`.

There is no ghost button outside the segmented control. Use a secondary button or a link.

### Cards and containers

- **Card** (`section`, `fieldset`, `.panel`): `--panel` background, 1px `--line` border, 12px radius, 18px padding, 14px vertical margin and `--shadow-1`. Padding is 14px at 600px and below.
- **Nested fieldset**: No border, background, padding or shadow. Never place a card inside a card.
- **Card header** (`.pair`): Title on the left, current value or period on the right. It wraps when space is short.
- **Advice** (`.advice`): `--fill` background, 12px padding and 8px radius. The `.loud` variant uses `--warn-soft` with a `--warn-text` title and a triangle.
- **Concerns** (`.concerns`): A `.advice.loud` list at the top of a measurement card, with one item per condition. Each item has a toned symbol, the effect and the next check. Omit the list for old readings.
- **Warning link** (`.warning`): Card shape with a `--warn-soft` background and `--warn-text`. It states the effect and the next check, and links to the relevant page.
- **Empty state** (`.empty`): `--well` background, 8px radius, centered text and 120px minimum height. Use `.tall` (430px) for the history chart to prevent a layout shift.

### Inputs and forms

- **Text field and select**: Full width, 44px minimum height, 16px text, `--fill` background, 1px `--text-3` border, 8px radius and `8px 12px` padding.
- **Label**: Above the field, with a 6px gap. Label groups have 14px vertical margins.
- **Placeholder**: Not used. Put required guidance in a label or hint.
- **Focus**: The same 2px outline as buttons.
- **Error**: Show the message in `--bad-text` below the form with `role="alert"`. Fields have no separate red border.
- **Radio group** (`.modes`): Native 20px radios in 44px rows, with a 10px label gap.
- **Switch** (`.option input`): 42px by 24px track, 12px radius and an 18px white thumb. Off is `--text-3`, on is `--accent`.
- **Save bar** (`.save`): One primary **Save** button, with **Discard** when a draft exists. The form state appears at the right.

Edits remain drafts until the user saves. Show "Saved" only after the receiver returns the new values.

A change that reconnects Wi-Fi replaces **Save** with **Reconnect Wi-Fi** or **Connect**. The user must then select **Confirm network** over the new connection within three minutes. Otherwise the receiver restores the previous settings.

### Navigation

- **Desktop**: Six equal columns in one `--panel` bar with a 12px radius, 4px padding and 4px gaps. Each link stacks a 20px icon over a 14px label.
- **Current page**: `--accent-fill` background, selected text color, weight 700 and an inset 3px `--accent-text` underline. Set `aria-current="page"`.
- **Hover**: `--fill-2` background.
- **Phone**: Three columns in two rows, with 17px icons beside the labels and 44px links. All six pages stay visible. Do not add a menu button.

### Status line

A symbol, a short sentence and an optional link sit below the device name. Reading age appears under the sentence when readings are old.

| Tone | Symbol | Color | Example |
|------|--------|-------|---------|
| `ok` | Check | `--ok-text` | Receiving. Beast output: sent in last 10 s |
| `warn` | Triangle | `--warn-text` | Readings delayed |
| `bad` | Circled X | `--bad-text` | Receiving. Beast output: records expired |
| `off` | Circle | `--text-3` | Readings paused |

A Beast concern changes the status line. A Wi-Fi concern changes only its stage, because a weak link does not prove that output is affected.

### Signal path

Four linked stages show Radio, Decoder, Network and Beast output in the order that messages travel. Each stage has an icon, a name, a state with its symbol, and one line of measurements. The Wi-Fi line gives the network name, signal and band. The Beast line gives the send rate and destination. A fault or concern adds its effect and the next check. `State` renders the same symbol and word in the header of each measurement card on Network.

The stage shows the first concern. Network lists all of them.

| Stage | Condition | State | Tone |
|-------|-----------|-------|------|
| Wi-Fi | Below -75 dBm for 15 s, or below -82 dBm for 5 s | Weak signal | `warn` |
| Wi-Fi | 3 or more disconnects in 5 minutes | Repeated disconnects | `warn` |
| Wi-Fi | Mean gateway latency of 50 ms or more, or ping loss of 5% or more, after 12 probes with a reply | Slow gateway | `warn` |
| Wi-Fi | Power saving not confirmed or not applied | Power saving unknown, Power saving not set | `warn` |
| Beast output | A record expired in the last 5 minutes | Records expired | `bad` |
| Beast output | A delay of 250 ms or more in the last 5 minutes | Delayed | `warn` | A 2px `--line-strong` connector runs vertically on small screens and horizontally from 960px.

### Data graphics

- **Statistics** (`.stats`): Three equal columns with 1px dividers. Label above, value below, then the period or source. `Stat` shows a missing value as "Unavailable" at 15px. Use "…" only while a first measurement is in progress. They become rows at 380px and below.
- **Gain scale**: 12px `--well` track with 1px ticks at the tuner's real steps. A 6px by 22px teal bar marks the actual gain. A 12px outlined diamond marks the target. The text legend repeats both values.
- **Gauge**: 8px `--well` track, `--data` fill and a 2px `--text` limit mark that extends 4px beyond each edge. State the limit in text.
- **Proportion bar** (`.bar`): 10px `--well` track with a `--data` fill. Decoder uses it for broadcasts, with `--text` for extra broadcasts, and for block time. A mean above the block time turns the fill `--bad-text` and adds a circled X to the value.
- **History range** (`.range`): A full-width teal gauge for the lowest to highest recorded rate. A 4px `--text` mark shows the current rate.
- **Strength bar**: 16px split bar with 2px gaps, ordered weak, moderate, strong. The legend gives limits, counts and percentages.
- **Live trend**: 100px plot with a 3px teal line. Break the line at missing readings. Never join across a gap.
- **Message history**: 120px bar plot above a 60px gain line with a 2px stroke. A 2px `--text` cursor marks the selection. Provide a slider, **Previous** and **Next** as alternatives to pointing.
- **Wi-Fi signal history**: 100px plot with a 3px teal step line on a fixed scale from -30 to -90 dBm. A 1px `--text` line marks the weak limit, -75 dBm. Text gives the range and the limit. The chart has no selection.
- **History conditions** (`.band`): 8px `--warn-text` marks below a history plot, one row per condition, with its name and interval numbers. Omit a condition that did not occur.
- **Wi-Fi bars**: Four 5px bars at 6, 10, 14 and 18px height. Always show the quality word and dBm value. The words are Strong from -55 dBm, Good from -67 dBm, Fair from -75 dBm, then Weak.
- **CPU cost**: Segments of 14px by 8px with a 2px gap and a text label. An unmeasured cost shows the label without segments.

### Rows and disclosures

- **Row** (`.row`): Label left, value right, 44px minimum height and a 1px divider. Missing values read "Unavailable", never zero.
- **Disclosure** (`details`): Native marker, 44px summary and weight 600. Put the current state or fault count in the closed summary, so users know whether to open it.

### Update steps

Upload, Restart, Verify and Confirm appear in an automatic grid with 130px minimum columns. Each step has a symbol, a name and one of these states: Not started, In progress, Done or Failed. The current step uses weight 600.

### Icons

Use Lucide outlines on a 24px grid, drawn at 20px with a 1.75px rounded stroke in `currentColor`. Add the path to `ui/src/icons.ts`. Icons are hidden from screen readers, so nearby text must carry the meaning.

## 5. Layout Principles

### Spacing

The layout uses small even steps rather than a strict multiple of 4.

| Step | Use |
|------|-----|
| 2px | Gaps between data segments |
| 4px | Navigation padding and gaps |
| 6px | Label to field, icon to button text |
| 8px | Tight groups and vertical button padding |
| 12px | Default inline gap, page heading to content |
| 14px | Card margins, column gutter and phone card padding |
| 16px | Page side padding and statistic margins |
| 18px | Desktop card padding |
| 24px | Page top padding |
| 32px | Page bottom padding, plus the device safe area |

### Grid

- **Page**: 1120px maximum width, centered, with 16px side padding.
- **Setup page**: 560px maximum width, one column.
- **Card grid** (`.cols`): One column, then two equal columns with a 14px gutter from 960px. A lone card spans both columns.
- **Alignment**: Cards align to the top and keep their natural height. Do not stretch a short card to match its neighbor.

### Whitespace

The layout is compact because the page is used for repeated checks. Spend space between groups, not inside a reading. Order each page by urgency: state, current measurements, controls, history, then technical details in disclosures.

### Placement

- The page that controls a service shows its current measurements. Receiver, Decoder and Network each own their stages of the signal path.
- On Decoder, use native radios for the three profiles. Keep Save and Discard above the read-only feature list. Label live measurements with the active profile and hide per-feature counts while previewing another profile.
- On Network, keep output and monitoring on the left. On the right, show the active connection before settings. Ethernet shows the live address, hostname and Device name disclosure. Wi-Fi shows signal and link measurements. Show only supported network controls. Startup selects the connection, so do not add a selector.
- Show the next Ethernet address separately from the live address. Put DHCP and Fixed address radios in a disclosure. Show the three address fields only for a fixed address. On dual boards, include this disclosure below automatic setup, outside the Wi-Fi form.
- On Ethernet and the BOOT setup hotspot, use separate Save actions for Wi-Fi credentials and band. Require an explicit Open network choice to omit a password. Hide scan and confirmation controls. Keep manual setup on the narrow page with Restart and no dashboard navigation.
- Keep since-restart totals of a service in disclosures on its page. Give each loss its cause, because records discarded without a connection are not a queue fault.
- Diagnostics shows faults since restart, health, device details and exports.

### Border radius

| Radius | Use |
|--------|-----|
| 1px to 2px | Signal bars, segments and legend marks |
| 3px | Data tracks and gauges |
| 8px (`--r-lg`) | Buttons, fields, navigation links, advice and empty states |
| 12px (`--r-xl`) | Cards, navigation bar and switches |
| 14px | 46px logo tile. It is 10px on the 36px phone tile |

## 6. Depth & Elevation

| Level | Treatment | Use |
|-------|-----------|-----|
| Recessed | `--well`, no border or shadow | Tracks, plots and empty states |
| Base | `--canvas` | Page |
| Low | `--panel`, 1px `--line`, `0 1px 2px rgb(17 24 39 / .05)` in light mode | Cards |
| Medium | Not used | None |
| High | Not used | None |

- **Dark mode**: Cards have no visible shadow. The lighter panel and translucent border create the separation.
- **Navigation bar**: `--panel` background without a border or shadow.
- **Controls**: Buttons and fields use `--fill`, one step away from the card.
- **Selection**: An inset `0 -3px` accent line marks the current item. It is not elevation.
- **Markers**: A 2px `--panel` ring separates a marker from the track behind it.
- **Overlays**: The interface has no modals, menus, toasts, gradients, blur or glass effects.

## 7. Do's and Don'ts

### Do

- Pair every status color with a symbol and a state word.
- Turn old readings gray with `.stale` on the page container, and show their age.
- State the effect and the next check for each fault, for example "No reception. Check the RTL-SDR cable and power."
- Use blue for actions and selection, and teal for measurements.
- Show gaps, missing values and zero as three different things.
- Give each chart a text reading and a keyboard control when it supports selection.
- Keep detailed counters in disclosures, with a useful summary while closed.
- Check each change in light, dark and forced-colors modes.
- Use existing variables, native controls and semantic elements first.

### Don't

- Don't call the output "delivered" because a TCP connection is open. Report only what the receiver observed.
- Don't show success before the receiver confirms it.
- Don't add web fonts, remote assets, images or a component library. The page must work offline and stay under 128 KiB compressed.
- Don't use color, gradients or illustrations as decoration.
- Don't use a chart color for text.
- Don't animate live numbers, charts or page changes.
- Don't hide navigation behind a menu button on phones.
- Don't nest cards or add heavier shadows to create emphasis.
- Don't derive a verdict from a gauge. Gain advice comes only from the firmware's reason.

## 8. Responsive Behavior

### Breakpoints

| Width | Changes |
|-------|---------|
| 960px and above | Cards use two columns. The signal path runs left to right in four columns |
| 601px to 959px | Cards use one column. Navigation stays in six columns |
| 600px and below | Page padding is `16px 10px 32px`. Cards use 14px padding. Navigation uses three columns. Paired fields stack |
| 381px to 600px | Units in the message strength statistics move below their values |
| 480px and below | Message strength and decoder timing headers stack |
| 380px and below | Statistics become label and value rows. Navigation text is 12px |

### Font sizes

| Element | Above 600px | 381px to 600px | 380px and below |
|---------|-------------|----------------|-----------------|
| Page heading | 24px | 24px | 24px |
| Live rate | 28px | 18px | 18px |
| Statistic | 21px | 18px | 18px |
| Statistic label | 14px | 13px | 13px |
| Statistic unit | 14px | 12px | 12px |
| Navigation | 14px | 13px | 12px |
| Body and buttons | 15px | 15px | 15px |
| Fields | 16px | 16px | 16px |

### Touch

- Buttons, fields, radio rows, disclosures, signal path links and phone navigation links are at least 44px high.
- Segmented buttons are the exception at 38px, inside a group with 3px padding.
- Charts use `touch-action: pan-y`, so a horizontal drag selects an interval and a vertical drag scrolls the page.
- **Previous** and **Next** give exact selection when chart bars are narrow.

### Accessibility and system settings

- **Theme**: Follow the system preference. Browsers without `light-dark()` get the light palette.
- **Reduced motion**: Gain markers move at once. Otherwise they use `transform 150ms cubic-bezier(.23, 1, .32, 1)`.
- **Forced colors**: Tracks use `Canvas` with a `CanvasText` outline, and data uses `CanvasText`. Switches return to their native appearance.
- **Overflow**: Pages must not scroll sideways at 320px. Long names and digests can wrap anywhere.

## 9. Agent Prompt Guide

### Quick color reference

| Purpose | Variable | Light | Dark |
|---------|----------|-------|------|
| Page | `--canvas` | `#EFF1F4` | `#0D0F12` |
| Card | `--panel` | `#FFFFFF` | `#16191E` |
| Main text | `--text` | `#1D1F23` | `#ECEDEF` |
| Supporting text | `--text-2` | `#4B5059` | `#B9BDC4` |
| Action | `--accent` | `#1F63E6` | `#1F63E6` |
| Measurement | `--data` | `#09758D` | `#4CC3E0` |

### Example component prompts

**Reading card**

> Add a Preact card for USB temperature. Use a `section` with an 18px `h2` and a `.stats` group of three readings. Put each label in regular `--text-2` and each value in bold `--text` at 21px, with its unit in `small`. Show "Unavailable" when a value is null. Use `Stat` for each reading. The `.stale` page container turns old values gray.

**Settings form**

> Create a settings card with a `fieldset`, an 18px `h2` and native radios in `.modes`. Use `useSettings` for the draft and render `form.actions` for Save, Discard and status. Do not apply changes before Save. Show errors with `role="alert"` below the actions.

**Limit gauge**

> Show the share of late blocks in a `.gauge`. Use an 8px `--well` track, a `--data` fill and a 2px `--text` mark at the limit. Put the name and percentage above it in a `.pair`. Put the comparison and scale below it in 13px text. Hide the graphic from screen readers, because the text gives the same facts.

**Fault notice**

> Add a warning link for a full SD card. Use `.warning`, link to `#/diagnostics`, and write the effect followed by the next check. Do not add an icon library, a toast or a close button.

### Iteration guide

1. Read `ui/style.css` and reuse an existing class before you add one.
2. If a card feels crowded, move counters into a `details` element. Do not reduce text below 12px.
3. If a reading needs emphasis, increase its weight or move it higher. Do not add a new color.
4. If a color is unclear, decide whether it is an action, a measurement or a state, then use that group.
5. If a header is too long on a phone, let `.pair` wrap before you add a breakpoint.
6. If you add a token, define it for both themes and in the `@supports not` fallback.
7. Check the page at 320, 390, 600, 960 and 1280px in both themes, then check forced colors and keyboard focus.
8. Run `(cd ui && bun install --frozen-lockfile && bun run build)` to check types and the size limit.
