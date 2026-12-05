import "./tokens.css";
import "./styles.css";
import { render } from "solid-js/web";
import { initTheme } from "./theme";
import { App } from "./App";

initTheme();
render(() => <App />, document.getElementById("app")!);
