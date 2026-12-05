import { onMount } from "solid-js";
import { createEditor, type EditorHandle } from "../editor";

export function Editor(props: { initial: string; onReady: (h: EditorHandle) => void; onRun: () => void; onError: (e: unknown) => void }) {
  let host!: HTMLDivElement;
  onMount(async () => {
    try {
      const handle = await createEditor(host, props.initial);
      handle.onRun(props.onRun);
      props.onReady(handle);
    } catch (e) {
      props.onError(e);
    }
  });
  return <div class="editor-host" ref={host} />;
}
