/* Independent analysis refresh: failures never change the live-reading status. */
(function (root) {
  const duration = value => value == null ? '—' : value < 1 ? '<1 min' : `${Math.round(value).toLocaleString()} min`;
  const date = ts => new Date(ts * 1000).toLocaleString('en-IN', { timeZone: 'Asia/Kolkata', day: 'numeric', month: 'short', year: 'numeric', hour: '2-digit', minute: '2-digit' });
  function series(band) {
    return [band.attempts.filter(a => a.status === 'completed').map(a => ({ x: a.started_ts * 1000, y: a.minutes })),
      band.daily.map(day => ({ x: day.day_ts * 1000, y: day.median_minutes, n: day.completed }))];
  }
  function mount(doc, win) {
    const el = id => doc.getElementById(id);
    if (!el('reduction350')) return;
    let chart, timer, latest, selected = '100-75';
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
      const band = summary.bands.find(band => band.key === selected) || summary.bands[0];
      if (!band) return;
      const label = `${band.start_pm25} → ${band.target_pm25}`;
      el('reductionBand').value = band.key;
      el('reductionLatest').textContent = duration(band.latest_minutes);
      el('reductionMedian').textContent = duration(band.latest_daily_median_minutes);
      const lastDay = [...band.daily].reverse().find(day => day.completed > 0);
      el('reductionMedianNote').textContent = lastDay ? `${lastDay.day} · ${lastDay.completed} completed` : 'No completed day yet.';
      const c = band.counts;
      el('reductionCounts').textContent = `${c.completed} completed across ${band.completed_days} ${band.completed_days === 1 ? 'day' : 'days'} · ${c.ongoing} ongoing · ${c.interrupted} interrupted`;
      el('reductionBandIntro').textContent = `${label} µg/m³ · All hours, including rebounds.`;
      const pending = !summary.ready || summary.has_more;
      el('reductionStatus').textContent = pending ? `Preparing retained history: ${summary.processed_count.toLocaleString()} readings processed. Results are provisional…`
        : c.completed ? `Full retained history processed. ${band.completed_days < 2 ? 'More completed days are needed for a trend.' : 'Daily medians and attempt counts are shown for this band.'}` : 'No completed attempts for this band in the retained history. See details for ongoing or interrupted attempts.';
      el('reductionCoverage').textContent = summary.coverage.first_ts == null ? 'No retained readings processed yet.'
        : `History processed: ${date(summary.coverage.first_ts)} – ${date(summary.coverage.last_ts)} IST. ${summary.processed_count.toLocaleString()} readings; ${summary.ignored_count} invalid or duplicate readings ignored. Earlier data already removed by retention cannot be recovered.`;
      const dailyRows = el('reductionDailyRows');
      dailyRows.replaceChildren();
      for (const day of [...band.daily].reverse()) {
        const tr = doc.createElement('tr');
        for (const value of [day.day, duration(day.median_minutes), day.completed, day.ongoing, day.interrupted]) {
          const td = doc.createElement('td'); td.textContent = value; tr.append(td);
        }
        dailyRows.append(tr);
      }
      const rows = el('reductionRows');
      rows.replaceChildren();
      for (const a of [...band.attempts].reverse()) {
        const tr = doc.createElement('tr');
        for (const value of [date(a.started_ts), a.status + (a.reason ? ` (${a.reason})` : ''), duration(a.minutes), duration(a.observed_minutes), `${Math.round(a.resolution_seconds)} s`]) {
          const td = doc.createElement('td'); td.textContent = value; tr.append(td);
        }
        rows.append(tr);
      }
      if (win.Chart) {
        const data = series(band);
        if (!chart) chart = new win.Chart(el('reduction350Chart'), {
          type: 'line', data: { datasets: [
            { label: 'Completed attempt', data: [], showLine: false, pointRadius: 4 },
            { label: 'Daily median', data: [], pointRadius: 2, borderWidth: 2, spanGaps: false }
          ] }, options: { responsive: true, maintainAspectRatio: false, animation: false, parsing: false,
            plugins: { colors: { enabled: false }, legend: { position: 'bottom' }, tooltip: { callbacks: { title: items => date(items[0].parsed.x / 1000) + ' IST', label: ctx => `${ctx.dataset.label}: ${duration(ctx.parsed.y)}${ctx.raw.n != null ? ` (${ctx.raw.n} completed)` : ''}` } } },
            scales: { x: { type: 'time', time: { unit: 'day' }, title: { display: true, text: 'Attempt started (dates in IST in details)' }, ticks: { callback: value => new Date(value).toLocaleDateString('en-IN', { timeZone: 'Asia/Kolkata', day: 'numeric', month: 'short' }) }, grid: {} },
              y: { beginAtZero: true, title: { display: true, text: 'Reduction time (minutes)' }, ticks: {}, grid: {} } }
          }
        });
        chart.data.datasets.forEach((dataset, i) => { dataset.data = data[i]; });
        chart.options.scales.y.title.text = `${label} µg/m³ (minutes)`;
        el('reduction350Chart').setAttribute('aria-label', `${label} PM2.5 reduction times and daily medians, with completion counts in the details`);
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
    el('reductionBand').addEventListener('change', event => {
      selected = event.target.value;
      if (latest) render(latest);
    });
    new win.MutationObserver(style).observe(doc.documentElement, { attributes: true, attributeFilter: ['data-theme'] });
    win.addEventListener('pagehide', () => win.clearTimeout(timer));
    refresh();
  }
  if (typeof module !== 'undefined' && module.exports) module.exports = { duration, series, mount };
  if (root.document) mount(root.document, root);
})(typeof window !== 'undefined' ? window : globalThis);
