"use strict";

const $ = (selector) => document.querySelector(selector);
const seconds = new Intl.NumberFormat("vi-VN", { minimumFractionDigits: 3, maximumFractionDigits: 3 });
const networkEvents = new Set(["JOIN", "PARENT", "ROUTE", "WITHDRAW", "NO-PATH", "LINK", "POISON", "REPAIR", "DTSN"]);
const faultEvents = new Set(["DROP", "RETRY", "TIMEOUT", "RANK-ERROR"]);

let state = null;
let selectedNode = 4;
let selectedLink = 2;
let selectedEvent = null;
let tab = "node";
let inspectorKey = "";
let layoutKey = "";
let playing = false;
let playTimer = null;
let commands = Promise.resolve();

function escape(text) {
  return String(text).replace(/[&<>"']/g, (ch) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[ch]);
}

function showError(message) {
  $("#error").textContent = message;
  $("#error").hidden = !message;
}

function endpoint(id) {
  return id === null ? "—" : `N${id}`;
}

function time(ms) {
  return seconds.format(ms / 1000);
}

function isJoined(node) {
  return node.root || node.parent !== null;
}

function renderClock() {
  $("#clock").textContent = `${time(state?.time ?? 0)} s`;
  $("#clock-mode").textContent = playing ? "Đang chạy" : "Tạm dừng";
  $(".clock").classList.toggle("playing", playing);
  $("#play").textContent = playing ? "Tạm dừng" : "Chạy";
  $("#play").setAttribute("aria-pressed", String(playing));
}

function line(canvas, a, b, color, width, dash, arrow = false) {
  canvas.strokeStyle = color;
  canvas.fillStyle = color;
  canvas.lineWidth = width;
  canvas.lineCap = "round";
  canvas.setLineDash(dash);
  canvas.beginPath();
  canvas.moveTo(a.x, a.y);
  canvas.lineTo(b.x, b.y);
  canvas.stroke();
  if (arrow) {
    const angle = Math.atan2(b.y - a.y, b.x - a.x);
    const tip = { x: a.x * .40 + b.x * .60, y: a.y * .40 + b.y * .60 };
    canvas.beginPath();
    canvas.moveTo(tip.x, tip.y);
    canvas.lineTo(tip.x - 9 * Math.cos(angle - .47), tip.y - 9 * Math.sin(angle - .47));
    canvas.lineTo(tip.x - 9 * Math.cos(angle + .47), tip.y - 9 * Math.sin(angle + .47));
    canvas.closePath();
    canvas.fill();
  }
}

function coordinates(rect) {
  return new Map(state.nodes.map((node) => [
    node.id, { x: rect.width * node.x / 100, y: rect.height * node.y / 100 },
  ]));
}

function drawLinks() {
  if (!state) return;
  const canvas = $("#links");
  const { width, height } = canvas.getBoundingClientRect();
  if (!width || !height) return;
  const ratio = window.devicePixelRatio || 1;
  canvas.width = Math.round(width * ratio);
  canvas.height = Math.round(height * ratio);
  const ctx = canvas.getContext("2d");
  ctx.scale(ratio, ratio);
  const points = coordinates({ width, height });

  for (const link of state.links) {
    const selected = tab === "link" && selectedLink === link.id;
    line(ctx, points.get(link.a), points.get(link.b),
      link.up ? (selected ? "#738cb1" : "#a6b7ce") : "#b44954",
      selected ? 3 : 1.5, link.up ? [] : [6, 5]);
  }
  for (const node of state.nodes) {
    if (node.parent === null) continue;
    line(ctx, points.get(node.id), points.get(node.parent), "#2358cc", 2.6, [], true);
  }
  if (state.probe) {
    const { path } = state.probe;
    for (let i = 1; i < path.length; i++) {
      line(ctx, points.get(path[i - 1]), points.get(path[i]), "#c78423", 4, [], true);
    }
  }
}

function renderGraph(create) {
  const box = $("#graph-nodes");
  if (create) {
    box.replaceChildren(...state.nodes.map((node) => {
      const button = document.createElement("button");
      button.type = "button";
      button.className = "graph-node";
      button.dataset.node = node.id;
      button.style.left = `${node.x}%`;
      button.style.top = `${node.y}%`;
      button.innerHTML = `<span class="node-label"><i class="pip"></i>${escape(node.name)}</span><span class="rank"></span>`;
      return button;
    }));
  }
  for (const node of state.nodes) {
    const button = box.querySelector(`[data-node="${node.id}"]`);
    button.classList.toggle("is-root", node.root);
    button.classList.toggle("is-detached", !isJoined(node));
    button.setAttribute("aria-pressed", String(tab === "node" && selectedNode === node.id));
    button.setAttribute("aria-label", `${node.name} N${node.id}${isJoined(node) ? `, rank ${node.rank}` : ", chưa nối DODAG"}`);
    button.querySelector(".rank").textContent = `N${node.id} · R ${node.rank === 65535 ? "∞" : node.rank}`;
  }
  drawLinks();
}

function renderNode(node) {
  const rows = node.routes.map((route) => `<tr>
    <td>${escape(route.target)}</td><td>${endpoint(route.via)}</td><td>${route.sequence}</td>
    <td>${route.expires === null ? "∞" : `${time(Math.max(0, route.expires - state.time))} s`}</td></tr>`).join("");
  const routes = rows ? `<div class="routes"><table><thead>
    <tr><th>Target /128</th><th>Via</th><th>Seq</th><th>Còn lại</th></tr></thead><tbody>${rows}</tbody></table></div>`
    : '<p class="empty">Chưa có route xuống.</p>';
  const health = node.root ? "Root" : isJoined(node) ? "Đã tham gia" :
    node.version === null ? "Chưa tham gia" : "Mất kết nối";
  return `<div class="inspect-title"><h3>${escape(node.name)} · N${node.id}</h3>
    <span class="status ${isJoined(node) ? "" : "off"}">${health}</span></div>
    <p class="address">${escape(node.address)}<br>${escape(node.local)}</p>
    <dl class="fields">
      <dt>Rank / DAGRank</dt><dd>${node.rank === 65535 ? "∞" : `${node.rank} / ${Math.floor(node.rank / state.minHop)}`}</dd>
      <dt>Preferred parent</dt><dd>${endpoint(node.parent)}</dd>
      <dt>Parent set</dt><dd>${node.parents.map(endpoint).join(", ") || "—"}</dd>
      <dt>Version / DTSN</dt><dd>${node.version === null ? "—" : `${node.version} / ${node.dtsn}`}</dd>
      <dt>Trickle interval</dt><dd>${isJoined(node) ? node.interval + " ms" : "—"}</dd>
    </dl>
    ${routes}`;
}

function renderLink(link) {
  const choices = state.links.map((item) => `<option value="${item.id}" ${item.id === link.id ? "selected" : ""}>N${item.a} ↔ N${item.b}</option>`).join("");
  return `<div class="inspect-title"><h3>N${link.a} ↔ N${link.b}</h3>
    <span class="status ${link.up ? "" : "off"}">${link.up ? "Up" : "Down"}</span></div>
    <p class="address">Độ trễ một chiều · ${link.delay} ms</p>
    <form class="link-form" id="link-form">
      <label>Link<select id="link-choice">${choices}</select></label>
      <div class="link-fields">
        <label>Mất gói (%)<input id="link-loss" type="number" min="0" max="100" value="${link.loss}" required></label>
        <label>OF0 step<input id="link-cost" type="number" min="1" max="9" value="${link.cost}" required></label>
      </div>
      <div class="link-actions"><button type="submit">Áp dụng</button>
        <button type="button" id="toggle-link">${link.up ? "Ngắt link" : "Nối lại"}</button></div>
    </form>`;
}

function renderInspector() {
  $("#node-tab").setAttribute("aria-pressed", String(tab === "node"));
  $("#link-tab").setAttribute("aria-pressed", String(tab === "link"));
  const node = state.nodes.find((item) => item.id === selectedNode);
  const link = state.links.find((item) => item.id === selectedLink);
  if (tab === "link" && link) {
    const key = `${state.scenario}:${link.id}:${link.cost}:${link.loss}:${link.up}`;
    if (key !== inspectorKey) $("#inspect-body").innerHTML = renderLink(link);
    inspectorKey = key;
  } else {
    $("#inspect-body").innerHTML = node ? renderNode(node) : '<p class="empty">Chọn một node.</p>';
    inspectorKey = "";
  }

  const result = $("#probe-result");
  result.className = state.probe ? (state.probe.delivered ? "success" : "failure") : "";
  result.textContent = state.probe
    ? `${state.probe.delivered ? "Đã tới đích" : "Không tới đích"} · ${state.probe.path.map(endpoint).join(" → ")}${state.probe.delivered ? "" : ` · ${state.probe.reason}`}`
    : "";
}

function renderMetrics() {
  const totals = [
    ["Đã tham gia", `${state.nodes.filter(isJoined).length}/${state.nodes.length}`],
    ["DODAG version", state.nodes[0].version],
    ["DIO đã gửi", state.stats.dio],
    ["DIO bị suppress", state.stats.suppressed],
    ["DAO / ACK", `${state.stats.dao} / ${state.stats.ack}`],
    ["Bản tin bị mất", state.stats.dropped],
  ];
  $("#metrics").innerHTML = totals.map(([label, value]) => `<div class="metric"><span>${label}</span><strong>${value}</strong></div>`).join("");
}

function renderTimeline() {
  const filter = $("#event-filter").value;
  const visible = state.events.filter((event) =>
    filter === "all" || (filter === "changes" && networkEvents.has(event.kind)) ||
    (filter === "faults" && faultEvents.has(event.kind)) || filter === event.kind).slice(-70).reverse();
  const event = visible.find((entry) => entry.id === selectedEvent) ??
    visible.find((entry) => entry.bytes) ?? visible[0];
  const list = $("#events");
  const scroll = list.scrollTop;
  list.innerHTML = visible.map((entry) => `<button class="event" type="button" data-event="${entry.id}" aria-pressed="${entry.id === event?.id}">
    <time>${time(entry.time)}</time><b class="${faultEvents.has(entry.kind) ? "fault" : ""}">${escape(entry.kind)}</b>
    <span class="peers">${endpoint(entry.node)}${entry.peer === null ? "" : " → " + endpoint(entry.peer)}</span>
    <span>${escape(entry.text)}</span></button>`).join("") || '<p class="packet empty">Chưa có sự kiện khớp bộ lọc.</p>';
  list.scrollTop = scroll;
  const detail = $("#packet");
  if (!event) {
    detail.innerHTML = '<h3>Chi tiết sự kiện</h3><p>Chọn dòng trong nhật ký.</p>';
    return;
  }
  const data = event.bytes.split(" ");
  detail.innerHTML = `<h3>${escape(event.kind)} · N${event.node}</h3>
    <p>${escape(event.text)}</p>${event.bytes ? `<p>${escape(event.source)} → ${escape(event.destination)}</p>
    <p>ICMPv6 Type 155 · Code ${parseInt(data[1], 16)} · Checksum 0x${data[2]}${data[3]}</p>
    <pre aria-label="Bytes ICMPv6">${escape(event.bytes)}</pre>` : ""}`;
}

function render(snapshot, reset = false) {
  state = snapshot;
  const create = reset || layoutKey !== state.scenario || !$("#graph-nodes").children.length;
  if (create) {
    layoutKey = state.scenario;
    selectedNode = state.nodes.some((item) => item.id === 4) ? 4 : state.nodes[0].id;
    selectedEvent = null;
    selectedLink = Math.min(2, state.links.length - 1);
    inspectorKey = "";
    $("#scenario").value = state.scenario;
    $("#mode").value = state.mop;
    $("#seed").value = state.seed;
    for (const id of ["probe-source", "probe-target"]) {
      $(`#${id}`).innerHTML = state.nodes.map((item) => `<option value="${item.id}">${escape(item.name)} · N${item.id}</option>`).join("");
    }
    $("#probe-target").value = selectedNode;
    $("#refresh").disabled = state.mop === 0;
  }
  renderClock();
  renderGraph(create);
  renderInspector();
  renderMetrics();
  renderTimeline();
}

function command(data, options = {}) {
  const send = async () => {
    try {
      const response = await fetch(data ? "/api/command" : "/api/state", data ? {
        method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(data),
      } : undefined);
      const snapshot = await response.json();
      if (!response.ok || snapshot.error) throw new Error(snapshot.error || response.statusText);
      render(snapshot, options.reset);
      showError("");
      return true;
    } catch (error) {
      showError(`Không thể cập nhật mô phỏng. ${error.message}`);
      return false;
    }
  };
  commands = commands.then(send);
  return commands;
}

function pause() {
  playing = false;
  window.clearTimeout(playTimer);
  renderClock();
}

async function tick() {
  if (!playing) return;
  if (!await command({ action: "run", ms: 250 })) pause();
  if (playing) playTimer = window.setTimeout(tick, 250);
}

$("#play").addEventListener("click", () => {
  if (playing) {
    pause();
  } else {
    playing = true;
    renderClock();
    void tick();
  }
});
$("#step").addEventListener("click", () => { pause(); void command({ action: "step" }); });
$("#advance").addEventListener("click", () => command({ action: "run", ms: 1000 }));
$("#repair").addEventListener("click", () => command({ action: "repair" }));
$("#refresh").addEventListener("click", () => command({ action: "refresh" }));
$("#scenario-form").addEventListener("submit", (event) => {
  event.preventDefault();
  pause();
  void command({
    action: "reset", scenario: $("#scenario").value,
    seed: $("#seed").valueAsNumber, mop: Number($("#mode").value),
  }, { reset: true });
});
$("#probe-form").addEventListener("submit", (event) => {
  event.preventDefault();
  void command({ action: "probe", source: Number($("#probe-source").value), target: Number($("#probe-target").value) });
});

function select(kind) {
  if (!state) return;
  tab = kind;
  renderInspector();
  renderGraph(false);
}

$("#node-tab").addEventListener("click", () => select("node"));
$("#link-tab").addEventListener("click", () => select("link"));
$("#graph-nodes").addEventListener("click", (event) => {
  const button = event.target.closest("[data-node]");
  if (button) {
    selectedNode = Number(button.dataset.node);
    select("node");
  }
});

function segmentDistance(x, y, a, b) {
  const dx = b.x - a.x;
  const dy = b.y - a.y;
  const position = Math.max(0, Math.min(1, ((x - a.x) * dx + (y - a.y) * dy) / (dx * dx + dy * dy)));
  return Math.hypot(x - (a.x + position * dx), y - (a.y + position * dy));
}

$("#links").addEventListener("click", (event) => {
  if (!state) return;
  const rect = event.currentTarget.getBoundingClientRect();
  const points = coordinates(rect);
  let closest = 13;
  let selection = null;
  for (const link of state.links) {
    const distance = segmentDistance(event.clientX - rect.left, event.clientY - rect.top,
      points.get(link.a), points.get(link.b));
    if (distance < closest) {
      closest = distance;
      selection = link.id;
    }
  }
  if (selection !== null) {
    selectedLink = selection;
    select("link");
  }
});
$("#inspect-body").addEventListener("change", (event) => {
  if (event.target.id === "link-choice") {
    selectedLink = Number(event.target.value);
    select("link");
  }
});

function updateLink(toggle) {
  const link = state.links.find((item) => item.id === selectedLink);
  const form = $("#link-form");
  if (!link || !form.reportValidity()) return;
  void command({
    action: "link", id: link.id, up: toggle ? !link.up : link.up,
    loss: $("#link-loss").valueAsNumber, cost: $("#link-cost").valueAsNumber,
  });
}

$("#inspect-body").addEventListener("submit", (event) => {
  event.preventDefault();
  updateLink(false);
});
$("#inspect-body").addEventListener("click", (event) => {
  if (event.target.id === "toggle-link") updateLink(true);
});
$("#event-filter").addEventListener("change", () => {
  if (!state) return;
  selectedEvent = null;
  renderTimeline();
});
$("#events").addEventListener("click", (event) => {
  const button = event.target.closest("[data-event]");
  if (button) {
    selectedEvent = Number(button.dataset.event);
    renderTimeline();
    $("#events").querySelector(`[data-event="${selectedEvent}"]`)?.focus({ preventScroll: true });
  }
});
new ResizeObserver(drawLinks).observe($("#graph"));
void command(null, { reset: true });
