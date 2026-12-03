const form = document.getElementById('registration-form');
const isuInput = document.getElementById('isu');
const nameInput = document.getElementById('full-name');
const message = document.getElementById('form-message');
const submitButton = document.getElementById('submit-button');

const params = new URLSearchParams(window.location.search);
const token = params.get('token');

function showMessage(text, type) {
    message.textContent = text;
    message.className = `form-message ${type}`;
}

if (!token) {
    form.hidden = true;

    showMessage(
        'Ссылка регистрации недействительна или не содержит токен.',
        'error'
    );
}

form.addEventListener('submit', async (event) => {
    event.preventDefault();

    const isu = isuInput.value.trim();
    const fullName = nameInput.value.trim();

    if (!isu || !fullName) {
        showMessage('Заполните все поля.', 'error');
        return;
    }

    submitButton.disabled = true;
    submitButton.textContent = 'Регистрация...';

    message.className = 'form-message hidden';

    try {
        const response = await fetch('/api/register-card', {
            method: 'POST',
            headers: {
                'Content-Type': 'application/json'
            },
            body: JSON.stringify({
                token,
                isu,
                full_name: fullName
            })
        });

        const data = await response.json();

        if (!response.ok) {
            throw new Error(
                data.error || 'Не удалось зарегистрировать карту.'
            );
        }

        form.reset();

        showMessage(
            'Карта успешно зарегистрирована!',
            'success'
        );

        // После успешной регистрации токен больше не нужен.
        window.history.replaceState(
            {},
            document.title,
            window.location.pathname
        );
    } catch (error) {
        showMessage(error.message, 'error');
    } finally {
        submitButton.disabled = false;
        submitButton.textContent = 'Зарегистрировать карту';
    }
});