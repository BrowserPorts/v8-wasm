import { createEffect, createSignal, For, onCleanup, Show } from "solid-js";
import { ACCENTS, FLAVORS, type Accent, type Flavor } from "../theme";
import { icon } from "../icons";

/**
 * Stellite theme picker popover: 4 Catppuccin flavour preview cards and a recessed
 * track of all 14 Catppuccin accent swatches.
 */
export function ThemePicker(props: {
  flavor: Flavor;
  accent: Accent;
  onFlavorChange: (flavor: Flavor) => void;
  onAccentChange: (accent: Accent) => void;
}) {
  const [open, setOpen] = createSignal(false);
  let wrapEl!: HTMLDivElement;

  createEffect(() => {
    if (!open()) return;
    const onPointerDown = (e: MouseEvent) => {
      if (wrapEl && !wrapEl.contains(e.target as Node)) setOpen(false);
    };
    const onKeyDown = (e: KeyboardEvent) => {
      if (e.key === "Escape") setOpen(false);
    };
    window.addEventListener("mousedown", onPointerDown);
    window.addEventListener("keydown", onKeyDown);
    onCleanup(() => {
      window.removeEventListener("mousedown", onPointerDown);
      window.removeEventListener("keydown", onKeyDown);
    });
  });

  const activeFlavorLabel = () => FLAVORS.find((f) => f.value === props.flavor)?.label ?? "Mocha";
  const activeAccentLabel = () => ACCENTS.find((a) => a.value === props.accent)?.label ?? "Mauve";

  return (
    <div class="theme-pop-wrap" ref={wrapEl}>
      <button
        type="button"
        class={"btn sm ghost theme-trigger" + (open() ? " is-on" : "")}
        aria-haspopup="dialog"
        aria-expanded={open()}
        aria-label={`Theme, ${activeFlavorLabel()}, ${activeAccentLabel()}`}
        onClick={() => setOpen((v) => !v)}
      >
        {icon("palette", 14)}
        <span class="theme-trigger-dot" aria-hidden="true" />
      </button>

      <Show when={open()}>
        <div class="theme-popover" role="dialog" aria-label="Theme">
          <div class="theme-pop-sec">
            <div class="theme-pop-head">
              <span class="lbl">Flavour</span>
              <span class="xs dimmer mono">{activeFlavorLabel()}</span>
            </div>
            <div class="theme-cards" role="group" aria-label="Catppuccin flavour">
              <For each={FLAVORS}>
                {(option) => (
                  <button
                    type="button"
                    class={"theme-card" + (props.flavor === option.value ? " is-active" : "")}
                    aria-pressed={props.flavor === option.value}
                    onClick={() => props.onFlavorChange(option.value)}
                  >
                    <span class={`theme-pv t-${option.value} a-${props.accent}`} aria-hidden="true">
                      <span class="theme-pv-side">
                        <i />
                        <i class="is-accent" />
                        <i />
                      </span>
                      <span class="theme-pv-main">
                        <i class="is-text" />
                        <i />
                        <span class="theme-pv-row">
                          <i />
                          <i />
                          <i class="is-accent" />
                        </span>
                      </span>
                      <Show when={props.flavor === option.value}>
                        <span class="theme-pv-check">{icon("check", 10)}</span>
                      </Show>
                    </span>
                    <span class="c g2">
                      <span class="theme-card-name">{option.label}</span>
                      <span class="theme-card-note">{option.note}</span>
                    </span>
                  </button>
                )}
              </For>
            </div>
          </div>

          <div class="theme-pop-sec">
            <div class="theme-pop-head">
              <span class="lbl">Accent</span>
              <span class="xs dimmer mono">{activeAccentLabel()}</span>
            </div>
            <div class="swatches" role="radiogroup" aria-label="Catppuccin accent">
              <For each={ACCENTS}>
                {(opt) => {
                  const active = () => props.accent === opt.value;
                  return (
                    <button
                      type="button"
                      role="radio"
                      aria-checked={active()}
                      aria-label={opt.label}
                      title={opt.label}
                      class={"swatch" + (active() ? " is-active" : "")}
                      onClick={() => props.onAccentChange(opt.value)}
                    >
                      <span class="swatch-dot" style={{ "--swatch": `var(${opt.cssVar})` }} />
                    </button>
                  );
                }}
              </For>
            </div>
          </div>
        </div>
      </Show>
    </div>
  );
}
