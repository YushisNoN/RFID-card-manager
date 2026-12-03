let cards = [];
let editingUid = null;

function setStatus(message, isError = false) {
    const el = document.getElementById('cards-status');
    el.textContent = message;
    el.style.color = isError ? '#e58b8b' : '#8fd19e';
}

async function apiRequest(url, options = {}) {
    const response = await fetch(url, {
        cache: 'no-store',
        ...options
    });
    const data = await response.json();
    if (!response.ok) {
        throw new Error(data.error || `HTTP ${response.status}`);
    }
    return data;
}

async function loadCards() {
    try {
        const data = await apiRequest('/api/cards', { method: 'GET' });
        cards = data.items || [];
        renderCards();
    } catch (err) {
        setStatus(`Ошибка загрузки: ${err.message}`, true);
    }
}

async function saveEdit(oldUid, uidInput, isuInput, nameInput) {
    try {
        await apiRequest('/api/cards/update', {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify({
                old_uid: oldUid,
                uid: uidInput.value.trim(),
                isu: isuInput.value.trim(),
                full_name: nameInput.value.trim()
            })
        });
        editingUid = null;
        setStatus('Запись обновлена');
        await loadCards();
    } catch (err) {
        setStatus(`Ошибка сохранения: ${err.message}`, true);
    }
}

async function removeCard(card) {
    const label = `${card.full_name || 'без имени'} (ИСУ ${card.isu}, UID ${card.uid})`;
    if (!window.confirm(`Удалить запись: ${label}?`)) {
        return;
    }

    try {
        await apiRequest('/api/cards/delete', {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify({ uid: card.uid })
        });
        if (editingUid === card.uid) {
            editingUid = null;
        }
        setStatus('Запись удалена');
        await loadCards();
    } catch (err) {
        setStatus(`Ошибка удаления: ${err.message}`, true);
    }
}

function makeTextCell(text, className = '') {
    const td = document.createElement('td');
    td.textContent = text;
    if (className) td.className = className;
    return td;
}

function makeInputCell(value, maxLength) {
    const td = document.createElement('td');
    const input = document.createElement('input');
    input.className = 'cards-input';
    input.value = value;
    input.maxLength = maxLength;
    td.appendChild(input);
    return { td, input };
}

function renderCards() {
    const tbody = document.getElementById('cards-body');
    tbody.innerHTML = '';

    if (cards.length === 0) {
        const tr = document.createElement('tr');
        const td = document.createElement('td');
        td.colSpan = 5;
        td.textContent = 'зарегистрированных карт пока нет';
        td.style.textAlign = 'center';
        tr.appendChild(td);
        tbody.appendChild(tr);
        return;
    }

    cards.forEach(card => {
        const tr = document.createElement('tr');
        const isEditing = editingUid === card.uid;

        if (isEditing) {
            const uidField = makeInputCell(card.uid, 20);
            const isuField = makeInputCell(card.isu, 6);
            const nameField = makeInputCell(card.full_name, 160);

            tr.appendChild(uidField.td);
            tr.appendChild(isuField.td);
            tr.appendChild(nameField.td);
            tr.appendChild(
                makeTextCell(
                    card.issued ? 'на руках' : 'на полке',
                    card.issued ? 'action-issued' : 'action-repeat'
                )
            );

            const tdActions = document.createElement('td');
            const wrap = document.createElement('div');
            wrap.className = 'cards-actions';

            const saveBtn = document.createElement('button');
            saveBtn.className = 'btn-refresh';
            saveBtn.textContent = 'сохранить';
            saveBtn.addEventListener('click', () =>
                saveEdit(card.uid, uidField.input, isuField.input, nameField.input)
            );

            const cancelBtn = document.createElement('button');
            cancelBtn.className = 'btn-refresh';
            cancelBtn.textContent = 'отмена';
            cancelBtn.addEventListener('click', () => {
                editingUid = null;
                renderCards();
            });

            wrap.appendChild(saveBtn);
            wrap.appendChild(cancelBtn);
            tdActions.appendChild(wrap);
            tr.appendChild(tdActions);
        } else {
            tr.appendChild(makeTextCell(card.uid));
            tr.appendChild(makeTextCell(card.isu));
            tr.appendChild(makeTextCell(card.full_name || '—'));
            tr.appendChild(
                makeTextCell(
                    card.issued ? 'на руках' : 'на полке',
                    card.issued ? 'action-issued' : 'action-repeat'
                )
            );

            const tdActions = document.createElement('td');
            const wrap = document.createElement('div');
            wrap.className = 'cards-actions';

            const editBtn = document.createElement('button');
            editBtn.className = 'btn-refresh';
            editBtn.textContent = 'исправить';
            editBtn.addEventListener('click', () => {
                editingUid = card.uid;
                setStatus('');
                renderCards();
            });

            const delBtn = document.createElement('button');
            delBtn.className = 'btn-refresh btn-danger';
            delBtn.textContent = 'удалить';
            delBtn.addEventListener('click', () => removeCard(card));

            wrap.appendChild(editBtn);
            wrap.appendChild(delBtn);
            tdActions.appendChild(wrap);
            tr.appendChild(tdActions);
        }

        tbody.appendChild(tr);
    });
}

document.addEventListener('DOMContentLoaded', () => {
    loadCards();
    document.getElementById('refresh-cards-btn')
        .addEventListener('click', () => {
            setStatus('');
            loadCards();
        });
});
