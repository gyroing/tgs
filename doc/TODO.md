# To do

What comes next, most useful first. Done items leave this list for
the CHANGELOG; the reasons of a choice go to DECISIONS.md. Measures
against Firefox: tests/wpt, and screenshots of real sites compared
by RMSE (the 38 sites surveys of 2026-11-03 and 2026-12-08).

## Rendering, in the plan

- Element scrolling, what is left (the wheel and scripts are in):
  keys (arrows, Page Down, Space) for the element last clicked,
  dragging its bar, `scroll-behavior: smooth`, scroll snap, the
  `scroll` event of the page itself.
- Iframes, the next steps (the first, pages without scripts, is in):
  scripts in an iframe's page, in a runtime of its own (embedded
  videos, maps); a realm shared with same-origin parents
  (contentWindow, contentDocument); postMessage across origins
  through an opaque WindowProxy (payment forms, Turnstile, hCaptcha);
  third-party cookies partitioned by top-level site. Text selection
  inside an iframe.
- The 2D canvas, what is left: `filter`, `letterSpacing` and
  `wordSpacing`, `direction: rtl`, `CanvasPattern.setTransform()`,
  `createImageBitmap()` and `ImageBitmap`, `OffscreenCanvas`, a video
  frame or an SVG image as the source of `drawImage()`, a dot for a
  zero-length subpath with round or square caps, wide-gamut color
  spaces. No WebGL (`getContext('webgl')` is null).
- The 2D canvas, what differs: a pattern takes its source's pixels
  when it first paints, not when it is made (a canvas drawn again in
  between gives the new picture, and the taint comes then: Firefox
  taints when the pattern is set). Fixing it needs a copy that goes
  with the pattern, and elements out of the tree live as long as the
  document.
- The 2D canvas, what is slow: a path of many lines that each cross
  the whole bitmap (100,000 random ones: 3.5 s to fill, 7 s to
  stroke; a million is the limit). poly_scan() sorts every crossing
  of every sub-row again: an active list kept in x order would not.
  A clip made when the budget is spent clips nothing. A stroke under
  a transform that is not a turn and one scale is not cut to the
  bitmap in the pen's space (coordinates past 10 million are dropped
  there).
- WebSocket and EventSource (live pages: chats, tickers, dashboards).
- IndexedDB (web apps keep their state there; feature tests that find
  none give up).
- `Referer` on navigations (links, forms, redirections) with
  `document.referrer` and `Referrer-Policy`: only the requests a page
  makes carry one today.
- CSS animations and transitions that run: a box animated from
  `opacity: 0` forever stays invisible (mozilla.org's hero, survey
  R14).
- `@container` queries, multi-column layout (`columns`), right to
  left text and `writing-mode`, animated GIFs.
- Form controls: list boxes (`<select multiple>`, `size` above 1)
  that scroll, show and pick their selected options, a `range` that
  slides, a color picker, date fields.
- Shadow DOM, what is left: `slot.assign()` (manual assignment),
  `setHTMLUnsafe()` / `parseHTMLUnsafe()` with declarative roots,
  `getHTML()` with shadow roots, `clonable` roots cloned with their
  host, the `shadowrootdelegatesfocus` / `-clonable` /
  `-serializable` attributes of declarative roots, `delegatesFocus`
  for a click on the host, `<script>` inside declarative shadow trees
  (never run), `slotchange` for changes made by the parser,
  `link.sheet` (null, in shadow trees and out), the `::before`
  mapping of `exportparts`, `cookieStore` change events. A shadow
  root's `<style>` elements and its adopted sheets order their
  `@layer`s apart. An `on*` handler runs before the listeners added
  before it.

## Rendering, found by the survey of 2026-12-08

Reduced cases and the report: notes/soie-site-survey-2026-12-08. No
surveyed site was hurt by a missing canvas, WebSocket, IndexedDB,
`@container`, columns or right to left text: what follows was.

- GitLab's explore page is empty under its breadcrumb (R12), old
  Reddit's login dialog (a web component from a dynamic `import()`)
  never shows (R13): causes not found yet, maybe a promise rejected in
  silence (see `unhandledrejection` below).
- SVG without a `viewBox`: percentages are taken of 100 x 100
  (lobste.rs' logo, R1) and an image sized in mm, in, cm or pt is
  drawn 3.78 times too large (Debian's icons, R2).
- `position: absolute; display: block` with `left: auto` after inline
  content is placed at the end of the line instead of under it
  (debian.org, R3).
- A flex container stretched by its grid row does not use that height
  (go.dev, R5).
- `object-position` is ignored with `object-fit: cover` (R4).
- `navigator.language` is always en-US while `Accept-Language`
  follows the locale: a site picks two languages at once (framasoft,
  R10).
- Font size keywords: `x-small` is 12 px and `small` 13.33 px, 10 and
  13 in Firefox (lwn.net, R6).
- `text-wrap: balance` (R7), `border-image` (linuxfr, R8), ICO images
  (R9), `SVGAnimatedString` (radio.net throws, R11): not there.
- Text-heavy pages drift down by 2 to 8 px over a screen (R15; the
  `normal` line height was ruled out).
- To look at: Wikipedia's "Appearance" button shown (R16), a narrower
  consent dialog on DistroWatch (R17), a button that wraps on LinuxFr
  (R18).
- Tables: cells of a row aligned on their baselines.

## Video sites, tried on 2026-12-08

- archive.org plays at the second click only: its page waits for the
  metadata of a preloaded video (`preload="metadata"`) and reloads
  its playlist when they come, which here is two seconds into the
  film. A player that opens for the metadata alone (one range, no
  decoding) would do, for the first video of a page at least. Its
  player is 427 x 240 in a larger black box, and a `TypeError: cannot
  read property 'length' of undefined` comes at the second click.
- Media events come out of order: `playing` before `loadedmetadata`,
  and the clock runs before the first bytes are there (without
  sound: the frames of the first seconds are dropped as late).
- Wikimedia Commons: video.js opens its dialog but throws (`no setter
  for property`, `labelchange_` of undefined) and shows next to
  nothing (18 frames in 16 s).
- YouTube at 60 frames a second shows 1 frame in 5 while its scripts
  hold the page's thread (0.1.12 did the same); a plain `<video>`
  (w3.org/2010/05/video/mediaevents.html) shows them all.
- `SOIE_DEBUG_JS_START` is refused by a page's Content Security
  Policy (YouTube): the debugging script is not the page's.

## Rendering, small

- `<details>` without a `<summary>`: its "Details" line does not
  open it on a click yet.
- Only the nearest text decoration is drawn, not those of every
  decorating ancestor (an underlined link in a struck paragraph).
- inset, outset, groove and ridge borders: their shades differ a
  little from Firefox's.
- Dashed borders on square corners: Firefox puts a whole dash on each
  corner and stretches the gaps; Soie keeps a fixed pitch.
- MDN's home page: its content column was reported too far left.
  Not reproduced from the two sheets saved (global and homepage: the
  named lines through var() are right); to check on a whole saved
  copy. Two line name lists side by side (`[a] [b]`, after var())
  are invalid for browsers, merged by Soie.
- Mojeek: "Mojeek User Survey" drawn inside the search box, icons
  right of "News" drawn as thin lines. To study on a saved copy.

## JavaScript

- `Intl` in other languages than English (CLDR data), real time zone
  names.
- The JS heap limit from the memory free at start, without the
  256 MB floor: on a 512 MB live system the kernel kills the browser
  on github.com before the limit is reached.

- `unhandledrejection` is never fired.
- Error and DOMException objects cannot be cloned (postMessage,
  structuredClone throw).
- `navigator.hardwareConcurrency` is 1: ALTCHA runs a single worker.

## Speed

- Nothing of the November audit was measured on a real Atom or as a
  32-bit build: time a wheel notch and the pelote video there.
- Video: the ALSA path of the frame dropping was only read (tests run
  without sound); a poster frame for `preload`; the loop filter is off
  while late (blocks between key frames).
- A full-width sticky header going down still has its rows painted at
  each step (keeping its pixels needs a proof that nothing passes
  over it).
- dom.js is compiled at the first page of each process (20 ms here,
  a quarter of a second on an Atom): bytecode made at build time. The
  UA style sheet is parsed again for each document; var() values are
  tokenized again per element.
- Conic and repeating radial gradients, and those whose color and
  alpha change together, are still computed per pixel.
- `linear-gradient(red 50%, blue 50%)` on an odd height splits its
  middle row (sinf of 180 degrees is not 0): exact directions for the
  four straight angles.
- A rounded overflow: hidden box paints its content through a mask,
  without the solid fast paths: 18 % slower for a whole page inside
  one.

## Tests and measures

- `xsoie -o` reads the user's own storage (a dark theme chosen on
  slitaz.org was applied to the survey's shot): it should start with
  an empty one, as it ignores the settings. It shoots as soon as no
  timer is pending, 3 s at most (a consent wall that comes later is
  missed, requests in flight are not waited for), and `-H` counts the
  34 px bar: an option for the wait, the page's height asked for.
- More WPT folders than flexbox and grid: css-tables, css-position,
  css-multicol, css-contain, html/canvas/element.
- The 55 canvas pages compared with Firefox
  (notes/soie-canvas-tests, references made by Firefox 153) are not
  in the tree: only tests/js/canvas.html is. Nor the fuzzer of the
  canvas API and its ASan and UBSan build (same place, fuzz/): a
  `make fuzz` would keep the review's net.

## Release and site

- Retake the site's comparisons with the new version (they show
  0.1.2).
- The wok receipt follows each release tag (x86_64/wok/soie).
