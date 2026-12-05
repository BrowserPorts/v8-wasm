import { Show } from "solid-js";

export function Spinner(props: { label?: string }) {
  return (
    <div class="spin-row" role="status" aria-live="polite">
      <span class="spin" aria-hidden="true" />
      <Show when={props.label}>
        <span class="spin-label">{props.label}</span>
      </Show>
    </div>
  );
}
