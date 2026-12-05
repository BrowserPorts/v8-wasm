// Zero-dependency accessible tooltip trigger styled in the Stellite design language.
import { createSignal, createUniqueId, onCleanup, Show, type JSX } from "solid-js";
import { Portal } from "solid-js/web";

export function Tip(props: {
  label: string;
  class?: string;
  onClick?: () => void;
  disabled?: boolean;
  "aria-label"?: string;
  "aria-pressed"?: boolean;
  "aria-expanded"?: boolean;
  children: JSX.Element;
}) {
  const tipId = createUniqueId();
  const [open, setOpen] = createSignal(false);
  const [pos, setPos] = createSignal({ x: 0, y: 0 });
  let btnEl!: HTMLButtonElement;
  let openTimer: number | undefined;
  let closeTimer: number | undefined;

  const updatePos = () => {
    if (!btnEl) return;
    const rect = btnEl.getBoundingClientRect();
    const x = Math.min(window.innerWidth - 16, Math.max(16, rect.left + rect.width / 2));
    const y = rect.bottom + 8;
    setPos({ x, y });
  };

  const show = (immediate = false) => {
    window.clearTimeout(closeTimer);
    window.clearTimeout(openTimer);
    if (immediate) {
      updatePos();
      setOpen(true);
      return;
    }
    openTimer = window.setTimeout(() => {
      updatePos();
      setOpen(true);
    }, 320);
  };

  const hide = (immediate = false) => {
    window.clearTimeout(openTimer);
    window.clearTimeout(closeTimer);
    if (immediate) {
      setOpen(false);
      return;
    }
    closeTimer = window.setTimeout(() => setOpen(false), 60);
  };

  onCleanup(() => {
    window.clearTimeout(openTimer);
    window.clearTimeout(closeTimer);
  });

  return (
    <>
      <button
        ref={btnEl}
        type="button"
        class={props.class}
        disabled={props.disabled}
        aria-label={props["aria-label"] ?? props.label}
        aria-pressed={props["aria-pressed"]}
        aria-expanded={props["aria-expanded"]}
        aria-describedby={open() ? tipId : undefined}
        onClick={() => {
          hide(true);
          props.onClick?.();
        }}
        onMouseEnter={() => show(false)}
        onMouseLeave={() => hide(false)}
        onFocus={() => show(true)}
        onBlur={() => hide(true)}
        onKeyDown={(e) => {
          if (e.key === "Escape") hide(true);
        }}
      >
        {props.children}
      </button>
      <Show when={open()}>
        <Portal>
          <div
            id={tipId}
            role="tooltip"
            class="st-tip"
            style={{
              left: `${pos().x}px`,
              top: `${pos().y}px`,
            }}
          >
            {props.label}
          </div>
        </Portal>
      </Show>
    </>
  );
}
