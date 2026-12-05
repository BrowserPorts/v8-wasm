// Stellite Catppuccin theme state: all 4 flavours (Mocha, Macchiato, Frappé, Latte)
// and all 14 Catppuccin accents. Tokens live in tokens.css; switching updates the
// documentElement classes, data attributes, theme-color meta, and Monaco/Shiki theme.

export type Flavor = "mocha" | "macchiato" | "frappe" | "latte";

export type Accent =
  | "rosewater"
  | "flamingo"
  | "pink"
  | "mauve"
  | "red"
  | "maroon"
  | "peach"
  | "yellow"
  | "green"
  | "teal"
  | "sky"
  | "sapphire"
  | "blue"
  | "lavender";

export interface FlavorOption {
  value: Flavor;
  label: string;
  note: string;
  mantle: string;
}

export interface AccentOption {
  value: Accent;
  label: string;
  cssVar: string;
}

export const FLAVORS: FlavorOption[] = [
  { value: "mocha", label: "Mocha", note: "Deep dark", mantle: "#181825" },
  { value: "macchiato", label: "Macchiato", note: "Warm dark", mantle: "#1e2030" },
  { value: "frappe", label: "Frappé", note: "Muted dusk", mantle: "#292c3c" },
  { value: "latte", label: "Latte", note: "Soft light", mantle: "#e6e9ef" },
];

export const ACCENTS: AccentOption[] = [
  { value: "rosewater", label: "Rosewater", cssVar: "--rosewater" },
  { value: "flamingo", label: "Flamingo", cssVar: "--flamingo" },
  { value: "pink", label: "Pink", cssVar: "--pink" },
  { value: "mauve", label: "Mauve", cssVar: "--mauve" },
  { value: "red", label: "Red", cssVar: "--red" },
  { value: "maroon", label: "Maroon", cssVar: "--maroon" },
  { value: "peach", label: "Peach", cssVar: "--peach" },
  { value: "yellow", label: "Yellow", cssVar: "--yellow" },
  { value: "green", label: "Green", cssVar: "--green" },
  { value: "teal", label: "Teal", cssVar: "--teal" },
  { value: "sky", label: "Sky", cssVar: "--sky" },
  { value: "sapphire", label: "Sapphire", cssVar: "--sapphire" },
  { value: "blue", label: "Blue", cssVar: "--blue" },
  { value: "lavender", label: "Lavender", cssVar: "--lav" },
];

const FLAVOR_STORAGE_KEY = "v8pg.flavor";
const ACCENT_STORAGE_KEY = "v8pg.accent";

const FLAVOR_SET = new Set<string>(FLAVORS.map((f) => f.value));
const ACCENT_SET = new Set<string>(ACCENTS.map((a) => a.value));
const FLAVOR_MANTLE: Record<Flavor, string> = Object.fromEntries(FLAVORS.map((f) => [f.value, f.mantle])) as Record<Flavor, string>;

const flavorListeners = new Set<(f: Flavor) => void>();
const accentListeners = new Set<(a: Accent) => void>();

function isFlavor(v: string | null | undefined): v is Flavor {
  return Boolean(v && FLAVOR_SET.has(v));
}

function isAccent(v: string | null | undefined): v is Accent {
  return Boolean(v && ACCENT_SET.has(v));
}

function applyClasses(flavor: Flavor, accent: Accent) {
  const el = document.documentElement;
  for (const f of FLAVORS) el.classList.remove(`t-${f.value}`);
  for (const a of ACCENTS) el.classList.remove(`a-${a.value}`);
  el.classList.add("root", `t-${flavor}`, `a-${accent}`);
  el.dataset.flavor = flavor;
  el.dataset.accent = accent;
  const meta = document.querySelector('meta[name="theme-color"]');
  if (meta) meta.setAttribute("content", FLAVOR_MANTLE[flavor]);
}

export function initTheme(): { flavor: Flavor; accent: Accent; embed: boolean } {
  const params = new URLSearchParams(location.search);
  const qFlavor = params.get("flavor");
  const qAccent = params.get("accent");
  const embedParam = params.get("embed");

  let savedFlavor: string | null = null;
  let savedAccent: string | null = null;
  try {
    savedFlavor = localStorage.getItem(FLAVOR_STORAGE_KEY);
    savedAccent = localStorage.getItem(ACCENT_STORAGE_KEY);
  } catch {}

  const flavor: Flavor = isFlavor(qFlavor) ? qFlavor : isFlavor(savedFlavor) ? savedFlavor : "mocha";
  const accent: Accent = isAccent(qAccent) ? qAccent : isAccent(savedAccent) ? savedAccent : "mauve";
  const embed = embedParam === "1" || embedParam === "true" || document.documentElement.dataset.embed === "1";

  applyClasses(flavor, accent);
  if (embed) document.documentElement.dataset.embed = "1";
  return { flavor, accent, embed };
}

export function currentFlavor(): Flavor {
  const f = document.documentElement.dataset.flavor;
  return isFlavor(f) ? f : "mocha";
}

export function currentAccent(): Accent {
  const a = document.documentElement.dataset.accent;
  return isAccent(a) ? a : "mauve";
}

export function isEmbedMode(): boolean {
  return document.documentElement.dataset.embed === "1";
}

export function shikiTheme(f: Flavor = currentFlavor()): string {
  return `catppuccin-${f}`;
}

export function setFlavor(f: Flavor) {
  applyClasses(f, currentAccent());
  try {
    localStorage.setItem(FLAVOR_STORAGE_KEY, f);
  } catch {}
  flavorListeners.forEach((cb) => cb(f));
}

export function setAccent(a: Accent) {
  applyClasses(currentFlavor(), a);
  try {
    localStorage.setItem(ACCENT_STORAGE_KEY, a);
  } catch {}
  accentListeners.forEach((cb) => cb(a));
}

export function onFlavorChange(cb: (f: Flavor) => void): () => void {
  flavorListeners.add(cb);
  return () => flavorListeners.delete(cb);
}

export function onAccentChange(cb: (a: Accent) => void): () => void {
  accentListeners.add(cb);
  return () => accentListeners.delete(cb);
}
