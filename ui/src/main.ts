// Entry point: starts the UI on the transport the page runs on.
import { browserTransport } from "./bridge/browser-transport.ts";
import { startSineless } from "./start.ts";
import "./styles.css";

startSineless(browserTransport(window));
