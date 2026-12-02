/* Independent analysis refresh: failures never change the live-reading status. */
(function (root) {
  const duration = value => value == null ? '—' : value < 1 ? '<1 min' : `${Math.round(value).toLocaleString()} min`;
  const date = ts => new Date(ts * 1000).toLocaleString('en-IN', { timeZone: 'Asia/Kolkata', day: 'numeric', month: 'short', year: 'numeric', hour: '2-digit', minute: '2-digit' });
  function series(attempts) {
    return [attempts.filter(a => a.status === 'completed').map(a => ({ x: a.started_ts * 1000, y: a.minutes })),
      attempts.filter(a => a.rolling_median_minutes != null).map(a => ({ x: a.started_ts * 1000, y: a.rolling_median_minutes }))];
  }
  function mount(doc, win) {
    const el = id => doc.getElementById(id);
    if (!el('reduction350')) return;
    let chart, timer, latest;
    function style() {
      if (!chart) return;
      const css = win.getComputedStyle(doc.documentElement);
      const text = css.getPropertyValue('--text').trim(), muted = css.getPropertyValue('--muted').trim();
      chart.data.datasets[0].borderColor = chart.data.datasets[0].backgroundColor = muted;
      chart.data.datasets[0].pointBackgroundColor = chart.data.datasets[0].pointBorderColor = muted;
      chart.data.datasets[1].borderColor = chart.data.datasets[1].pointBorderColor = text;
      chart.data.datasets[1].pointBackgroundColor = text;
      chart.data.datasets[1].backgroundColor = 'transparent';
      chart.options.plugins.legend.labels.color = text;
      for (const axis of Object.values(chart.options.scales)) { axis.ticks.color = muted; axis.title.color = muted; axis.grid.color = css.getPropertyValue('--border').trim(); }
      chart.update('none');
    }
    function render(summary) {
      latest = summary;
      el('reductionLatest').textContent = duration(summary.latest_minutes);
      el('reductionMedian').textContent = duration(summary.recent_median_minutes);
      el('reductionMedianNote').hidden = summary.recent_median_minutes != null;
      const c = summary.counts;
      el('reductionCounts').textContent = `${c.completed} completed · ${c.ongoing} ongoing · ${c.interrupted} interrupted`;
      const pending = !summary.ready || summary.has_more;
      el('reductionStatus').textContent = pending ? `Preparing retained history: ${summary.processed_count.toLocaleString()} readings processed. Results are provisional…`
        : c.completed ? 'All available history processed. Unfinished attempts appear in the details below.' : 'No completed 350 → 175 attempts in the available history. See details for ongoing or interrupted attempts.';
      el('reductionCoverage').textContent = summary.coverage.first_ts == null ? 'No retained readings processed yet.'
        : `History processed: ${date(summary.coverage.first_ts)} – ${date(summary.coverage.last_ts)} IST. ${summary.processed_count.toLocaleString()} readings; ${summary.ignored_count} invalid or duplicate readings ignored. Earlier data already removed by retention cannot be recovered.`;
      const rows = el('reductionRows');
      rows.replaceChildren();
      for (const a of [...summary.attempts].reverse()) {
        const tr = doc.createElement('tr');
        for (const value of [date(a.started_ts), a.status + (a.reason ? ` (${a.reason})` : ''), duration(a.minutes), duration(a.observed_minutes), `${Math.round(a.resolution_seconds)} s`]) {
          const td = doc.createElement('td'); td.textContent = value; tr.append(td);
        }
        rows.append(tr);
      }
      if (win.Chart) {
        const data = series(summary.attempts);
        if (!chart) chart = new win.Chart(el('reduction350Chart'), {
          type: 'line', data: { datasets: [
            { label: 'Completed attempt', data: [], showLine: false, pointRadius: 4 },
            { label: 'Latest 5 median', data: [], pointRadius: 2, borderWidth: 2, spanGaps: false }
          ] }, options: { responsive: true, maintainAspectRatio: false, animation: false, parsing: false,
            plugins: { colors: { enabled: false }, legend: { position: 'bottom' }, tooltip: { callbacks: { title: items => date(items[0].parsed.x / 1000) + ' IST', label: ctx => `${ctx.dataset.label}: ${duration(ctx.parsed.y)}` } } },
            scales: { x: { type: 'time', time: { unit: 'day' }, title: { display: true, text: 'Attempt started (dates in IST in details)' }, ticks: { callback: value => new Date(value).toLocaleDateString('en-IN', { timeZone: 'Asia/Kolkata', day: 'numeric', month: 'short' }) }, grid: {} },
              y: { beginAtZero: true, title: { display: true, text: 'Minutes to 175 µg/m³' }, ticks: {}, grid: {} } }
          }
        });
        chart.data.datasets.forEach((dataset, i) => { dataset.data = data[i]; });
        style();
      }
    }
    async function request(url, options) {
      const response = await win.fetch(url, { ...options, signal: win.AbortSignal.timeout(20000) });
      if (!response.ok) throw new Error(`Analysis request failed (${response.status})`);
      return response.json();
    }
    async function refresh() {
      let delay = 15000;
      try {
        let summary = await request('/api/reduction-time-summary');
        render(summary);
        if (!summary.ready || summary.has_more) {
          const result = await request('/api/reduction-time-sync', { method: 'POST' });
          summary = await request('/api/reduction-time-summary');
          render(summary);
          delay = result.busy ? 3000 : summary.has_more ? 750 : 15000;
        }
      } catch (error) {
        el('reductionStatus').textContent = latest ? 'Analysis refresh failed. Showing the last available results; retrying shortly.' : 'Analysis is temporarily unavailable. Retrying shortly.';
      } finally { timer = win.setTimeout(refresh, delay); }
    }
    new win.MutationObserver(style).observe(doc.documentElement, { attributes: true, attributeFilter: ['data-theme'] });
    win.addEventListener('pagehide', () => win.clearTimeout(timer));
    refresh();
  }
  if (typeof module !== 'undefined' && module.exports) module.exports = { duration, series, mount };
  if (root.document) mount(root.document, root);
})(typeof window !== 'undefined' ? window : globalThis);
