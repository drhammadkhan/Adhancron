// Adhan library on the microSD card. Served after app.js as part of /ui.js.
const libraryLabel = file => file.builtin ? 'Built-in adhan' : file.name.replace(/\.mp3$/i, '');
const librarySource = file => file.builtin ? 'Internal storage'
  : file.synced ? `SD card, ${librarySize(file.size)}, updated from GitHub` : `SD card, ${librarySize(file.size)}`;

function librarySize(bytes) {
  if (bytes >= 1073741824) return `${(bytes / 1073741824).toFixed(1)} GB`;
  return bytes >= 1048576 ? `${(bytes / 1048576).toFixed(1)} MB` : `${Math.max(1, Math.round(bytes / 1024))} KB`;
}

async function libraryRequest(url, options) {
  const response = await fetch(url, options);
  const text = await response.text();
  if (!response.ok) throw new Error(text || 'The device could not complete that request.');
  return text;
}

function libraryFill(select, files, value, random) {
  select.innerHTML = '';
  if (random) select.add(new Option('Random (never a Fajr adhan)', 'random'));
  files.forEach(file => select.add(new Option(libraryLabel(file), file.name)));
  select.value = value;
}

function libraryButton(text, action) {
  const button = document.createElement('button');
  button.type = 'button';
  button.className = 'button button-secondary compact';
  button.textContent = text;
  button.addEventListener('click', () => action(button));
  return button;
}

function renderLibrary(data) {
  libraryFill(byId('library-fajr'), data.files, data.fajr, false);
  libraryFill(byId('library-others'), data.files, data.others, true);
  const list = byId('library-list');
  list.innerHTML = '';
  data.files.forEach(file => {
    const row = document.createElement('div');
    row.className = 'upload-row';
    row.style.marginTop = '12px';
    const text = document.createElement('div');
    const title = document.createElement('strong');
    title.textContent = libraryLabel(file);
    const note = document.createElement('p');
    note.className = 'field-note';
    const roles = [librarySource(file)];
    if (file.name === data.fajr) roles.push('Fajr');
    if (file.name === data.others) roles.push('Dhuhr to Isha');
    note.textContent = roles.join(' · ');
    const rotation = document.createElement('label');
    rotation.className = 'field-note';
    const checkbox = document.createElement('input');
    checkbox.type = 'checkbox';
    checkbox.checked = file.rotation;
    checkbox.title = 'Include in the random choice';
    checkbox.addEventListener('change', () => libraryAction(
      `/api/adhans/rotation?name=${encodeURIComponent(file.name)}&on=${checkbox.checked ? 1 : 0}`));
    rotation.append(checkbox, ' Random');
    if (file.fajr_only) {
      rotation.textContent = 'Fajr only';
      rotation.title = 'Fajr recordings are never used for the random choice';
    }
    const actions = document.createElement('div');
    actions.append(libraryButton('Play', button => libraryPlay(file.name, button)));
    if (!file.builtin && !file.synced) {
      actions.append(' ', libraryButton('Delete', () => {
        if (confirm(`Delete ${libraryLabel(file)} from the SD card?`)) {
          libraryAction(`/api/adhans/delete?name=${encodeURIComponent(file.name)}`);
        }
      }));
    }
    text.append(title, note);
    row.append(text, rotation, actions);
    list.append(row);
  });
  byId('library-storage').textContent = (data.sd_mounted
    ? `${data.files.length - (data.files[0]?.builtin ? 1 : 0)} of ${data.max_files} recordings on the SD card · ${librarySize(data.sd_free)} free of ${librarySize(data.sd_total)}`
    : 'Insert a FAT32 microSD card to add more adhans. The built-in adhan is used until then.')
    + (data.fajr_sync ? ` · ${data.fajr_sync}` : '');
  byId('library-upload').disabled = !data.sd_mounted;
}

async function loadLibrary() {
  try {
    renderLibrary(JSON.parse(await libraryRequest('/api/adhans')));
  } catch (error) {
    setNotice(byId('library-notice'), error.message, true);
  }
}

async function libraryAction(url, body) {
  try {
    setNotice(byId('library-notice'), await libraryRequest(url, { method: 'POST', body }));
  } catch (error) {
    setNotice(byId('library-notice'), error.message, true);
  }
  await loadLibrary();
}

async function libraryPlay(name, button) {
  button.disabled = true;
  try {
    setNotice(byId('library-notice'), await libraryRequest(`/api/play?name=${encodeURIComponent(name)}`, { method: 'POST' }));
  } catch (error) {
    setNotice(byId('library-notice'), error.message, true);
  } finally {
    button.disabled = false;
  }
}

function saveLibrarySelection() {
  const body = new URLSearchParams({ fajr: byId('library-fajr').value, others: byId('library-others').value });
  libraryAction('/api/adhans/select', body);
}

async function uploadLibraryAdhan(button) {
  const file = byId('library-audio').files[0];
  if (!file) {
    setNotice(byId('library-notice'), 'Choose an MP3 file first.', true);
    return;
  }
  button.disabled = true;
  setNotice(byId('library-notice'), 'Uploading to the SD card...');
  await libraryAction(`/api/adhans?name=${encodeURIComponent(file.name)}`, file);
  byId('library-audio').value = '';
}

// Confirm which file was chosen, since the file input itself is hidden.
const uploadNotices = { 'library-audio': 'library-notice', 'adhan-audio': 'adhan-upload', 'takbeer-audio': 'takbeer-upload' };
function initFileChoices() {
  Object.entries(uploadNotices).forEach(([inputId, noticeId]) => {
    const input = byId(inputId);
    if (!input) return;
    input.addEventListener('change', event => {
      // Uploads save on their own, so do not raise the unsaved-changes dock.
      event.stopPropagation();
      if (input.files[0]) setNotice(byId(noticeId), `Ready to upload: ${input.files[0].name}. Press Upload.`);
    });
    input.addEventListener('input', event => event.stopPropagation());
  });
}

function initLibrary() {
  initFileChoices();
  const library = byId('adhan-library');
  if (!library) return;
  // Library changes save immediately, so keep them away from the settings
  // form's unsaved-changes dock.
  ['input', 'change'].forEach(type => library.addEventListener(type, event => event.stopPropagation()));
  byId('library-fajr').addEventListener('change', saveLibrarySelection);
  byId('library-others').addEventListener('change', saveLibrarySelection);
  byId('library-upload').addEventListener('click', event => uploadLibraryAdhan(event.currentTarget));
  loadLibrary();
}

initLibrary();
