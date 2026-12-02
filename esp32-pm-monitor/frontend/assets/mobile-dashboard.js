/* Mobile navigation moves the existing nodes, so data, filters and scroll stay
   intact. Desktop receives exactly the original section order and evidence. */
(function (root) {
  function mountMobileDashboard(doc, win) {
    const main = doc.getElementById('top');
    const nav = doc.querySelector('.mobile-tabs');
    if (!main || !nav) return null;
    const media = win.matchMedia('(max-width: 767px)');
    const reduced = win.matchMedia('(prefers-reduced-motion: reduce)');
    const sections = [main.querySelector('.dashboard-overview'),
      doc.getElementById('concentration'), doc.getElementById('overnight'), doc.getElementById('evidence')];
    const reduction = doc.getElementById('reduction350');
    if (reduction) sections.push(reduction);
    const tabs = [...nav.querySelectorAll('button')];
    const curves = sections[2].querySelector('.chart-wrap');
    const trend = sections[3].querySelector('.chart-wrap');
    const details = trend.querySelector('details');
    const detailNext = details.nextSibling;
    let pages = [], active = 0, purifierView = 'curves', scrollFrame = 0;
    let switcher, evidence, detailOpen, lastWidth = 0;
    let positions = [0, 0, 0];

    function resizeCharts() {
      win.requestAnimationFrame(() => {
        for (const id of ['pmChart', 'clearanceChart', 'overnightTrendChart', 'reduction350Chart']) {
          const chart = win.Chart?.getChart(doc.getElementById(id));
          if (chart) { chart.resize(); chart.update('none'); }
        }
      });
    }

    function markActive(index) {
      active = Math.max(0, Math.min(2, index));
      tabs.forEach((tab, i) => {
        if (i === active) tab.setAttribute('aria-current', 'page');
        else tab.removeAttribute('aria-current');
        pages[i].inert = i !== active;
        pages[i].setAttribute('aria-hidden', String(i !== active));
      });
    }

    function select(index, animate = true) {
      if (!pages.length) return;
      markActive(index);
      main.scrollTo({ left: active * main.clientWidth,
        behavior: animate && !reduced.matches ? 'smooth' : 'instant' });
      resizeCharts();
    }

    function showPurifier(view) {
      if (!['curves', 'trend', 'evidence', 'reduction'].includes(view)) return;
      purifierView = view;
      if (!pages.length) return;
      curves.hidden = view !== 'curves';
      sections[2].hidden = view === 'reduction';
      sections[3].hidden = view === 'curves' || view === 'reduction';
      if (reduction) reduction.hidden = view !== 'reduction';
      trend.hidden = view !== 'trend';
      evidence.hidden = view !== 'evidence';
      if (view === 'evidence') details.open = true;
      switcher.querySelector('select').value = view;
      resizeCharts();
    }

    function fromHash() {
      const hash = win.location.hash;
      if (hash === '#concentration') return select(1, false);
      if (hash === '#overnight' || hash === '#evidence' || hash === '#purifier-trend' || hash === '#reduction350') {
        select(2, false);
        showPurifier(hash === '#reduction350' ? 'reduction' : hash === '#evidence' ? 'evidence' : hash === '#purifier-trend' ? 'trend' : 'curves');
      } else if (hash === '#top') select(0, false);
    }

    function enable() {
      if (pages.length) return;
      detailOpen = details.open;
      pages = ['Now', 'History', 'Purifier'].map((name, i) => {
        const page = doc.createElement('div');
        page.className = 'mobile-page';
        page.id = `mobile${name}`;
        page.setAttribute('role', 'region');
        page.setAttribute('aria-labelledby', tabs[i].id);
        main.append(page);
        return page;
      });
      pages[0].append(sections[0]);
      pages[1].append(sections[1]);
      pages[2].append(...sections.slice(2));
      evidence = doc.createElement('div');
      evidence.className = 'chart-wrap mobile-evidence';
      evidence.append(details);
      sections[3].querySelector('.wrap').append(evidence);
      switcher = doc.createElement('div');
      switcher.className = 'purifier-views';
      const label = doc.createElement('label');
      label.textContent = 'Purifier view';
      label.setAttribute('for', 'purifierView');
      const selectView = doc.createElement('select');
      selectView.id = 'purifierView';
      ['curves', 'trend', 'evidence', 'reduction'].forEach((view, i) => {
        const option = doc.createElement('option');
        option.value = view;
        option.textContent = ['Overnight curves', 'Overnight trend', 'Overnight evidence', 'Reduction trends'][i];
        selectView.append(option);
      });
      selectView.addEventListener('change', () => showPurifier(selectView.value));
      switcher.append(label, selectView);
      pages[2].insertBefore(switcher, sections[2]);
      doc.documentElement.dataset.mobileDashboard = 'true';
      nav.hidden = false;
      pages.forEach((page, i) => { page.scrollTop = positions[i]; });
      showPurifier(purifierView);
      lastWidth = main.clientWidth;
      select(active, false);
      fromHash();
    }

    function disable() {
      if (!pages.length) return;
      positions = pages.map(page => page.scrollTop);
      curves.hidden = trend.hidden = sections[2].hidden = sections[3].hidden = false;
      if (reduction) reduction.hidden = false;
      trend.insertBefore(details, detailNext);
      details.open = detailOpen;
      switcher.remove();
      evidence.remove();
      sections.forEach(section => main.append(section));
      pages.forEach(page => page.remove());
      pages = [];
      delete doc.documentElement.dataset.mobileDashboard;
      nav.hidden = true;
      main.scrollTo({ left: 0, behavior: 'instant' });
      resizeCharts();
    }

    tabs.forEach((tab, i) => {
      tab.addEventListener('click', () => select(i));
      tab.addEventListener('keydown', event => {
        const next = event.key === 'ArrowRight' ? (i + 1) % 3
          : event.key === 'ArrowLeft' ? (i + 2) % 3
          : event.key === 'Home' ? 0 : event.key === 'End' ? 2 : null;
        if (next === null) return;
        event.preventDefault();
        select(next);
        tabs[next].focus();
      });
    });
    main.addEventListener('scroll', () => {
      if (!pages.length || scrollFrame) return;
      scrollFrame = win.requestAnimationFrame(() => {
        scrollFrame = 0;
        if (pages.length && main.clientWidth) markActive(Math.round(main.scrollLeft / main.clientWidth));
      });
    }, { passive: true });
    doc.addEventListener('click', event => {
      if (!pages.length) return;
      const anchor = event.target.closest('a[href^="#"]');
      if (!anchor || !['#top', '#concentration', '#overnight', '#evidence'].includes(anchor.hash)) return;
      event.preventDefault();
      select(anchor.hash === '#top' ? 0 : anchor.hash === '#concentration' ? 1 : 2);
      if (anchor.hash === '#evidence') showPurifier('evidence');
      if (anchor.classList.contains('skip-link')) main.focus({ preventScroll: true });
    });
    win.addEventListener('hashchange', () => { if (pages.length) fromHash(); });
    win.addEventListener('load', () => {
      if (pages.length && win.location.hash === '#reduction350') pages[2].scrollTop = 0;
    });
    win.addEventListener('resize', () => {
      if (pages.length && lastWidth !== main.clientWidth) {
        lastWidth = main.clientWidth;
        select(active, false);
      }
    });
    media.addEventListener('change', () => media.matches ? enable() : disable());
    if (media.matches) enable();
    return { select, showPurifier, enable, disable, get active() { return active; } };
  }
  if (typeof module !== 'undefined' && module.exports) module.exports = { mountMobileDashboard };
  if (root.document) mountMobileDashboard(root.document, root);
})(typeof window !== 'undefined' ? window : globalThis);
