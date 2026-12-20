(function () {
  'use strict';

  var rootStyles = getComputedStyle(document.documentElement);
  var COLORS = {
    black: { label: '黑', token: '--pen-black' },
    white: { label: '白', token: '--pen-white' },
    red: { label: '红', token: '--pen-red' },
    yellow: { label: '黄', token: '--pen-yellow' },
    green: { label: '绿', token: '--pen-green' },
    blue: { label: '蓝', token: '--pen-blue' }
  };
  var MODE_LABEL = { none: '不启用', pen: '批注', eraser: '橡皮' };
  var MODE_NOTE = {
    none: '进入放映后不激活任何工具，画面触控穿透给 PPT。',
    pen: '进入放映后自动启用批注并选中批注工具，画面触控直接书写。',
    eraser: '进入放映后自动启用批注并选中橡皮，画面触控直接擦除。'
  };

  function clone(obj) { return JSON.parse(JSON.stringify(obj)); }
  function colorValue(key) { return rootStyles.getPropertyValue(COLORS[key].token).trim(); }
  function pad(n) { return n < 10 ? '0' + n : String(n); }
  function nowTime() {
    var d = new Date();
    return pad(d.getHours()) + ':' + pad(d.getMinutes()) + ':' + pad(d.getSeconds());
  }

  var globalState = {
    enabled: true,
    profile: { collapsed: false, mode: 'none', kind: 'soft', width: 5, color: 'red', eraser: 64 }
  };

  var courses = [
    { id: 'chinese', name: '语文', initial: '语', current: false, enabled: true, profile: { collapsed: false, mode: 'pen', kind: 'soft', width: 5, color: 'black', eraser: 32 } },
    { id: 'math', name: '数学', initial: '数', current: true, enabled: true, profile: { collapsed: true, mode: 'pen', kind: 'hard', width: 8, color: 'red', eraser: 64 } },
    { id: 'english', name: '英语', initial: '英', current: false, enabled: false, profile: null },
    { id: 'physics', name: '物理', initial: '物', current: false, enabled: true, profile: { collapsed: true, mode: 'pen', kind: 'hard', width: 6, color: 'blue', eraser: 128 } },
    { id: 'chemistry', name: '化学', initial: '化', current: false, enabled: true, profile: { collapsed: false, mode: 'pen', kind: 'soft', width: 5, color: 'green', eraser: 64 } },
    { id: 'biology', name: '生物', initial: '生', current: false, enabled: false, profile: null },
    { id: 'history', name: '历史', initial: '史', current: false, enabled: false, profile: null },
    { id: 'it', name: '信息技术', initial: '信', current: false, enabled: true, profile: { collapsed: false, mode: 'pen', kind: 'soft', width: 4, color: 'blue', eraser: 32 } }
  ];

  var selectedId = 'math';
  var searchQuery = '';
  var masterOn = true;
  var lastSaved = '10:24:06';
  var lastSent = '10:24:06';

  var els = {
    courseList: document.getElementById('courseList'),
    courseFooter: document.getElementById('courseFooter'),
    courseSearch: document.getElementById('courseSearch'),
    formPanel: document.getElementById('formPanel'),
    formBody: document.getElementById('formBody'),
    formAvatar: document.getElementById('formAvatar'),
    formTitle: document.getElementById('formTitle'),
    formCurrentBadge: document.getElementById('formCurrentBadge'),
    formSubtitle: document.getElementById('formSubtitle'),
    copyBtn: document.getElementById('copyBtn'),
    resetBtn: document.getElementById('resetBtn'),
    independentLabel: document.getElementById('independentLabel'),
    independentHint: document.getElementById('independentHint'),
    independentSwitch: document.getElementById('independentSwitch'),
    inheritNote: document.getElementById('inheritNote'),
    modeNote: document.getElementById('modeNote'),
    widthRange: document.getElementById('widthRange'),
    widthOut: document.getElementById('widthOut'),
    colorName: document.getElementById('colorName'),
    strokePreview: document.getElementById('strokePreview'),
    previewMeta: document.getElementById('previewMeta'),
    savedState: document.getElementById('savedState'),
    savedText: document.getElementById('savedText'),
    masterSwitch: document.getElementById('masterSwitch'),
    noticeBar: document.getElementById('noticeBar'),
    noticeText: document.getElementById('noticeText'),
    resendBtn: document.getElementById('resendBtn'),
    statusCourse: document.getElementById('statusCourse'),
    statusState: document.getElementById('statusState'),
    statusPreset: document.getElementById('statusPreset'),
    statusPresetSub: document.getElementById('statusPresetSub'),
    statusChannel: document.getElementById('statusChannel'),
    statusSend: document.getElementById('statusSend'),
    channelDot: document.getElementById('channelDot'),
    channelTitle: document.getElementById('channelTitle'),
    channelSub: document.getElementById('channelSub'),
    copyModal: document.getElementById('copyModal'),
    copyModalDesc: document.getElementById('copyModalDesc'),
    copyList: document.getElementById('copyList'),
    copyModalClose: document.getElementById('copyModalClose'),
    copyCancel: document.getElementById('copyCancel'),
    copyConfirm: document.getElementById('copyConfirm'),
    toast: document.getElementById('toast')
  };

  var toastTimer = null;
  function showToast(message) {
    els.toast.textContent = message;
    els.toast.classList.add('show');
    clearTimeout(toastTimer);
    toastTimer = setTimeout(function () { els.toast.classList.remove('show'); }, 2400);
  }

  function findCourse(id) {
    for (var i = 0; i < courses.length; i++) {
      if (courses[i].id === id) return courses[i];
    }
    return null;
  }

  function summary(p) {
    return (p.collapsed ? '收起' : '展开') + ' · ' + MODE_LABEL[p.mode] + ' · ' +
      (p.kind === 'soft' ? '软笔' : '硬笔') + ' ' + p.width + 'px';
  }

  function currentTarget() {
    if (selectedId === '__global__') {
      return { isGlobal: true, profile: globalState.profile, editable: true };
    }
    var c = findCourse(selectedId);
    if (!c) return null;
    return {
      isGlobal: false,
      course: c,
      profile: c.enabled && c.profile ? c.profile : globalState.profile,
      editable: c.enabled
    };
  }

  function renderList() {
    var q = searchQuery.trim().toLowerCase();
    var html = '';
    html += '<button class="course-row' + (selectedId === '__global__' ? ' is-selected' : '') + (globalState.enabled ? '' : ' is-disabled') +
      '" type="button" data-course="__global__" role="option" aria-selected="' + (selectedId === '__global__') + '">' +
      '<span class="course-chip is-global"><svg width="14" height="14"><use href="#i-layers"/></svg></span>' +
      '<span class="course-info"><span class="course-name-line"><span class="course-name">全局默认</span></span>' +
      '<span class="course-sub">' + (globalState.enabled ? summary(globalState.profile) : '未启用 · 保持 loongpen 默认') + '</span></span>' +
      '<span class="course-state' + (globalState.enabled ? '' : ' is-inherit') + '"></span></button>';
    html += '<div class="course-row-sep"></div>';

    var visible = 0;
    var enabledCount = 0;
    courses.forEach(function (c) {
      if (c.enabled) enabledCount++;
      if (q && c.name.toLowerCase().indexOf(q) === -1) return;
      visible++;
      var profile = c.enabled && c.profile ? c.profile : globalState.profile;
      var sub = c.enabled ? (MODE_LABEL[profile.mode] === '不启用' ? (profile.collapsed ? '收起' : '展开') + ' · 不启用批注 · ' + (profile.kind === 'soft' ? '软笔' : '硬笔') + ' ' + profile.width + 'px' : summary(profile)) : '继承全局默认';
      html += '<button class="course-row' + (selectedId === c.id ? ' is-selected' : '') + (c.enabled ? '' : ' is-disabled') +
        '" type="button" data-course="' + c.id + '" role="option" aria-selected="' + (selectedId === c.id) + '">' +
        '<span class="course-chip">' + c.initial + '</span>' +
        '<span class="course-info"><span class="course-name-line"><span class="course-name">' + c.name + '</span>' +
        (c.current ? '<span class="mini-current">当前</span>' : '') + '</span>' +
        '<span class="course-sub">' + sub + '</span></span>' +
        '<span class="course-state' + (c.enabled ? '' : ' is-inherit') + '"></span></button>';
    });

    els.courseList.innerHTML = html;
    if (visible === 0) {
      els.courseList.insertAdjacentHTML('beforeend', '<div class="empty-list">没有匹配的课程</div>');
    }
    els.courseFooter.textContent = '共 ' + courses.length + ' 门课程 · ' + enabledCount + ' 门已独立配置';
  }

  function syncGroup(field, value) {
    var group = els.formPanel.querySelector('[data-field="' + field + '"]');
    if (!group) return;
    var buttons = group.querySelectorAll('button[data-value]');
    Array.prototype.forEach.call(buttons, function (btn) {
      var active = btn.getAttribute('data-value') === String(value);
      btn.classList.toggle('is-active', active);
      btn.setAttribute('aria-pressed', active ? 'true' : 'false');
    });
  }

  function renderPreview(profile, ownerName) {
    var NS = 'http://www.w3.org/2000/svg';
    var svg = els.strokePreview;
    while (svg.firstChild) svg.removeChild(svg.firstChild);
    var group = document.createElementNS(NS, 'g');
    var p0 = { x: 18, y: 66 }, p1 = { x: 58, y: 8 }, p2 = { x: 142, y: 88 }, p3 = { x: 202, y: 26 };
    var baseW = 1.4 + profile.width * 0.82;
    var fill = colorValue(profile.color);
    var samples = 84;
    for (var i = 0; i <= samples; i++) {
      var t = i / samples;
      var u = 1 - t;
      var x = u * u * u * p0.x + 3 * u * u * t * p1.x + 3 * u * t * t * p2.x + t * t * t * p3.x;
      var y = u * u * u * p0.y + 3 * u * u * t * p1.y + 3 * u * t * t * p2.y + t * t * t * p3.y;
      var factor = 1;
      if (profile.kind === 'soft') {
        var startTaper = Math.min(1, 0.52 + (t / 0.14) * 0.48);
        var endTaper = 1 - 0.45 * Math.max(0, (t - 0.7) / 0.3);
        factor = startTaper * endTaper;
      }
      var circle = document.createElementNS(NS, 'circle');
      circle.setAttribute('cx', x.toFixed(2));
      circle.setAttribute('cy', y.toFixed(2));
      circle.setAttribute('r', Math.max(0.6, (baseW * factor) / 2).toFixed(2));
      circle.setAttribute('fill', fill);
      group.appendChild(circle);
    }
    svg.appendChild(group);
    var kindLabel = profile.kind === 'soft' ? '软笔' : '硬笔';
    els.previewMeta.textContent = ownerName + ' · ' + kindLabel + ' ' + profile.width + 'px · ' + COLORS[profile.color].label;
  }

  function renderForm(animate) {
    var target = currentTarget();
    if (!target) return;
    var c = target.course;
    var p = target.profile;

    if (target.isGlobal) {
      els.formAvatar.textContent = '全';
      els.formTitle.textContent = '全局默认';
      els.formCurrentBadge.hidden = true;
      els.formSubtitle.textContent = '未单独配置或未启用独立配置的课程使用此预设';
      els.copyBtn.style.display = 'none';
      els.resetBtn.style.display = 'none';
      els.independentLabel.textContent = '对未配置课程生效';
      els.independentHint.textContent = '关闭后这些课程保持 loongpen 原有默认行为';
      els.independentSwitch.classList.toggle('on', globalState.enabled);
      els.independentSwitch.setAttribute('aria-checked', globalState.enabled ? 'true' : 'false');
      els.inheritNote.hidden = true;
      els.formPanel.classList.remove('is-inheriting');
      els.formBody.inert = false;
    } else {
      els.formAvatar.textContent = c.initial;
      els.formTitle.textContent = c.name;
      els.formCurrentBadge.hidden = !c.current;
      els.formSubtitle.textContent = '科目 · ' + (c.current ? '当前正在授课' : '独立预设');
      els.copyBtn.style.display = '';
      els.resetBtn.style.display = '';
      els.copyBtn.disabled = !c.enabled;
      els.resetBtn.disabled = !c.enabled;
      els.independentLabel.textContent = '启用独立配置';
      els.independentHint.textContent = '关闭后继承全局默认预设';
      els.independentSwitch.classList.toggle('on', c.enabled);
      els.independentSwitch.setAttribute('aria-checked', c.enabled ? 'true' : 'false');
      els.inheritNote.hidden = c.enabled;
      els.formPanel.classList.toggle('is-inheriting', !c.enabled);
      els.formBody.inert = !c.enabled;
    }

    syncGroup('collapsed', p.collapsed);
    syncGroup('mode', p.mode);
    syncGroup('kind', p.kind);
    syncGroup('color', p.color);
    syncGroup('eraser', p.eraser);
    els.widthRange.value = p.width;
    els.widthOut.textContent = p.width + ' px';
    els.colorName.textContent = COLORS[p.color].label;
    els.modeNote.textContent = MODE_NOTE[p.mode];
    renderPreview(p, target.isGlobal ? '全局默认' : c.name);

    if (animate) {
      els.formPanel.classList.remove('is-animating');
      void els.formPanel.offsetWidth;
      els.formPanel.classList.add('is-animating');
    }
  }

  function effectiveCurrentProfile() {
    if (!masterOn) return null;
    var current = null;
    courses.forEach(function (c) { if (c.current) current = c; });
    if (current && current.enabled && current.profile) return current.profile;
    if (globalState.enabled) return globalState.profile;
    return null;
  }

  function updateStatus() {
    var current = null;
    courses.forEach(function (c) { if (c.current) current = c; });
    if (current) els.statusCourse.textContent = current.name;

    var p = effectiveCurrentProfile();
    if (!masterOn) {
      els.statusPreset.textContent = '协作已暂停';
      els.statusPresetSub.textContent = '不发送课程预设';
    } else if (!p) {
      els.statusPreset.textContent = '保持 loongpen 默认';
      els.statusPresetSub.textContent = '未启用有效预设';
    } else {
      els.statusPreset.textContent = (p.collapsed ? '收起' : '展开') + ' · ' + MODE_LABEL[p.mode];
      els.statusPresetSub.textContent = (p.kind === 'soft' ? '软笔' : '硬笔') + ' ' + p.width + 'px · ' + COLORS[p.color].label + '色';
    }

    els.statusChannel.textContent = masterOn ? '已连接' : '已暂停';
    els.channelTitle.textContent = masterOn ? 'loongpen 已连接' : '协作已暂停';
    els.channelSub.textContent = masterOn ? '单向 Unix Socket' : '不发送课程预设';
    els.channelDot.style.opacity = masterOn ? '1' : '0.35';
    els.resendBtn.disabled = !masterOn;
    els.statusSend.textContent = '成功 · ' + lastSent;
  }

  function markSaved() {
    lastSaved = nowTime();
    lastSent = lastSaved;
    els.savedText.textContent = '已自动保存 · ' + lastSaved;
    els.savedState.classList.remove('is-pulsing');
    void els.savedState.offsetWidth;
    els.savedState.classList.add('is-pulsing');
    updateStatus();
  }

  function commitChange(shouldRenderForm) {
    markSaved();
    renderList();
    if (shouldRenderForm) renderForm(false);
    else {
      var target = currentTarget();
      if (target) {
        renderPreview(target.profile, target.isGlobal ? '全局默认' : target.course.name);
        els.previewMeta.textContent = (target.isGlobal ? '全局默认' : target.course.name) + ' · ' +
          (target.profile.kind === 'soft' ? '软笔' : '硬笔') + ' ' + target.profile.width + 'px · ' +
          COLORS[target.profile.color].label;
      }
    }
    updateStatus();
  }

  // Course selection
  els.courseList.addEventListener('click', function (event) {
    var row = event.target.closest('.course-row');
    if (!row) return;
    var id = row.getAttribute('data-course');
    if (id === selectedId) return;
    selectedId = id;
    renderList();
    renderForm(true);
  });

  els.courseSearch.addEventListener('input', function () {
    searchQuery = els.courseSearch.value;
    renderList();
  });

  // Field button groups
  els.formPanel.addEventListener('click', function (event) {
    var btn = event.target.closest('[data-field] button[data-value]');
    if (!btn) return;
    var target = currentTarget();
    if (!target || !target.editable) return;
    var field = btn.closest('[data-field]').getAttribute('data-field');
    var raw = btn.getAttribute('data-value');
    if (field === 'collapsed') target.profile.collapsed = raw === 'true';
    else if (field === 'eraser') target.profile.eraser = Number(raw);
    else target.profile[field] = raw;
    commitChange(true);
  });

  // Range
  els.widthRange.addEventListener('input', function () {
    var target = currentTarget();
    if (!target || !target.editable) return;
    target.profile.width = Number(els.widthRange.value);
    els.widthOut.textContent = target.profile.width + ' px';
    commitChange(false);
  });

  // Independent switch
  els.independentSwitch.addEventListener('click', function () {
    if (selectedId === '__global__') {
      globalState.enabled = !globalState.enabled;
      commitChange(true);
      return;
    }
    var c = findCourse(selectedId);
    if (!c) return;
    if (c.enabled) {
      c.enabled = false;
      c.profile = null;
      commitChange(true);
    } else {
      c.enabled = true;
      c.profile = clone(globalState.profile);
      commitChange(true);
      showToast('已启用「' + c.name + '」独立配置，并从全局默认复制参数');
    }
  });

  // Master switch
  els.masterSwitch.addEventListener('click', function () {
    masterOn = !masterOn;
    els.masterSwitch.classList.toggle('on', masterOn);
    els.masterSwitch.setAttribute('aria-checked', masterOn ? 'true' : 'false');
    els.noticeBar.classList.toggle('is-off', !masterOn);
    els.noticeText.innerHTML = masterOn
      ? '<strong>下一次放映生效</strong>课程变化只更新待用预设，不打断当前放映；退出 PPT 后重新进入放映时自动应用新预设。'
      : '<strong>协作已暂停</strong>课程变化不会发送给 loongpen；loongpen 保持上一次收到的预设。';
    updateStatus();
  });

  // Resend
  els.resendBtn.addEventListener('click', function () {
    if (!masterOn) return;
    lastSent = nowTime();
    updateStatus();
    els.resendBtn.classList.remove('is-spinning');
    void els.resendBtn.offsetWidth;
    els.resendBtn.classList.add('is-spinning');
    setTimeout(function () { els.resendBtn.classList.remove('is-spinning'); }, 650);
    showToast('已重新发送当前预设（单向通道，无回执）');
  });

  // Reset to global
  els.resetBtn.addEventListener('click', function () {
    var c = findCourse(selectedId);
    if (!c || !c.enabled) return;
    c.profile = clone(globalState.profile);
    commitChange(true);
    showToast('已将「' + c.name + '」恢复为全局默认参数');
  });

  // Copy modal
  function openCopyModal() {
    var c = findCourse(selectedId);
    if (!c || !c.enabled) return;
    els.copyModalDesc.textContent = '将「' + c.name + '」的当前参数复制到以下课程，并启用这些课程的独立配置。';
    var html = '';
    courses.forEach(function (other) {
      if (other.id === c.id) return;
      html += '<label class="copy-option"><input type="checkbox" value="' + other.id + '"><span>' + other.name + '</span>' +
        '<small>' + (other.enabled ? '已独立配置，将被覆盖' : '当前继承全局默认') + '</small></label>';
    });
    els.copyList.innerHTML = html;
    els.copyModal.hidden = false;
    var first = els.copyList.querySelector('input');
    if (first) first.focus();
  }

  function closeCopyModal() {
    els.copyModal.hidden = true;
  }

  els.copyBtn.addEventListener('click', openCopyModal);
  els.copyModalClose.addEventListener('click', closeCopyModal);
  els.copyCancel.addEventListener('click', closeCopyModal);
  els.copyModal.addEventListener('click', function (event) {
    if (event.target === els.copyModal) closeCopyModal();
  });
  document.addEventListener('keydown', function (event) {
    if (event.key === 'Escape' && !els.copyModal.hidden) closeCopyModal();
  });

  els.copyConfirm.addEventListener('click', function () {
    var source = findCourse(selectedId);
    if (!source || !source.enabled) return;
    var checked = els.copyList.querySelectorAll('input[type="checkbox"]:checked');
    if (!checked.length) {
      showToast('请至少选择一门课程');
      return;
    }
    var names = [];
    Array.prototype.forEach.call(checked, function (input) {
      var other = findCourse(input.value);
      if (!other) return;
      other.enabled = true;
      other.profile = clone(source.profile);
      names.push(other.name);
    });
    closeCopyModal();
    commitChange(true);
    showToast('已复制到：' + names.join('、'));
  });

  // Initial render
  renderList();
  renderForm(false);
  updateStatus();
  els.savedText.textContent = '已自动保存 · ' + lastSaved;
})();
