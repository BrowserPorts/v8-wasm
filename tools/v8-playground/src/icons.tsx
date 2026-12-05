import type { JSX } from "solid-js";
import PhPlay from "~icons/ph/play";
import PhPlayFill from "~icons/ph/play-fill";
import PhGauge from "~icons/ph/gauge";
import PhEraser from "~icons/ph/eraser";
import PhShareNetwork from "~icons/ph/share-network";
import PhMagicWand from "~icons/ph/magic-wand";
import PhCpu from "~icons/ph/cpu";
import PhCube from "~icons/ph/cube";
import PhFlask from "~icons/ph/flask";
import PhCaretRight from "~icons/ph/caret-right";
import PhCaretDown from "~icons/ph/caret-down";
import PhCaretLeft from "~icons/ph/caret-left";
import PhWarningCircle from "~icons/ph/warning-circle";
import PhWarning from "~icons/ph/warning";
import PhInfo from "~icons/ph/info";
import PhClock from "~icons/ph/clock";
import PhMemory from "~icons/ph/memory";
import PhGitDiff from "~icons/ph/git-diff";
import PhSlidersHorizontal from "~icons/ph/sliders-horizontal";
import PhCopy from "~icons/ph/copy";
import PhCheckBold from "~icons/ph/check-bold";
import PhX from "~icons/ph/x";
import PhArrowClockwise from "~icons/ph/arrow-clockwise";
import PhSun from "~icons/ph/sun";
import PhMoon from "~icons/ph/moon";
import PhStack from "~icons/ph/stack";
import PhBooks from "~icons/ph/books";
import PhPalette from "~icons/ph/palette";
import PhTerminalWindow from "~icons/ph/terminal-window";
import PhFlowArrow from "~icons/ph/flow-arrow";
import PhLightning from "~icons/ph/lightning";
import PhMagnifyingGlass from "~icons/ph/magnifying-glass";
import PhCode from "~icons/ph/code";
import PhTreeStructure from "~icons/ph/tree-structure";
import PhBroom from "~icons/ph/broom";
import PhArrowUpRight from "~icons/ph/arrow-up-right";
import PhCaretUp from "~icons/ph/caret-up";
import PhFunnel from "~icons/ph/funnel";

type PhIcon = (props: { width?: number | string; height?: number | string; class?: string; "aria-hidden"?: boolean }) => JSX.Element;

const MAP: Record<string, PhIcon> = {
  play: PhPlay as unknown as PhIcon,
  "play-fill": PhPlayFill as unknown as PhIcon,
  gauge: PhGauge as unknown as PhIcon,
  eraser: PhEraser as unknown as PhIcon,
  share: PhShareNetwork as unknown as PhIcon,
  format: PhMagicWand as unknown as PhIcon,
  cpu: PhCpu as unknown as PhIcon,
  boxes: PhCube as unknown as PhIcon,
  flask: PhFlask as unknown as PhIcon,
  chevron: PhCaretRight as unknown as PhIcon,
  "caret-down": PhCaretDown as unknown as PhIcon,
  "caret-left": PhCaretLeft as unknown as PhIcon,
  alert: PhWarningCircle as unknown as PhIcon,
  warn: PhWarning as unknown as PhIcon,
  info: PhInfo as unknown as PhIcon,
  clock: PhClock as unknown as PhIcon,
  memory: PhMemory as unknown as PhIcon,
  diff: PhGitDiff as unknown as PhIcon,
  settings: PhSlidersHorizontal as unknown as PhIcon,
  copy: PhCopy as unknown as PhIcon,
  check: PhCheckBold as unknown as PhIcon,
  x: PhX as unknown as PhIcon,
  rerun: PhArrowClockwise as unknown as PhIcon,
  sun: PhSun as unknown as PhIcon,
  moon: PhMoon as unknown as PhIcon,
  layers: PhStack as unknown as PhIcon,
  library: PhBooks as unknown as PhIcon,
  palette: PhPalette as unknown as PhIcon,
  terminal: PhTerminalWindow as unknown as PhIcon,
  pipeline: PhFlowArrow as unknown as PhIcon,
  lightning: PhLightning as unknown as PhIcon,
  search: PhMagnifyingGlass as unknown as PhIcon,
  code: PhCode as unknown as PhIcon,
  graph: PhTreeStructure as unknown as PhIcon,
  gc: PhBroom as unknown as PhIcon,
  "arrow-up-right": PhArrowUpRight as unknown as PhIcon,
  "caret-up": PhCaretUp as unknown as PhIcon,
  filter: PhFunnel as unknown as PhIcon,
};

export type IconName = keyof typeof MAP;

export function icon(name: IconName | string, size = 15, extraClass?: string): JSX.Element {
  const Comp = MAP[name] || (PhInfo as unknown as PhIcon);
  return <Comp width={size} height={size} class={extraClass ? `ic ${extraClass}` : "ic"} aria-hidden={true} />;
}
