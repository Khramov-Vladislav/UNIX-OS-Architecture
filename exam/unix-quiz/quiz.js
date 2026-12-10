'use strict';

const variants = window.UNIX_EXAM_VARIANTS;
const storageKey = 'unix-exam-trainer-v1';
const elements = Object.fromEntries(
  [...document.querySelectorAll('[id]')].map(element => [element.id, element]),
);
const narrowLayout = window.matchMedia('(max-width: 800px)');
let currentVariant = 0;
const attempts = variants.map(() => emptyAttempt());
let jumpButtons = [];

function emptyAttempt() {
  return { position: 0, selections: {}, checked: {}, graded: false };
}

function restore() {
  try {
    const saved = JSON.parse(localStorage.getItem(storageKey) || 'null');
    if (!saved) return;

    if (Number.isInteger(saved.variant) && variants[saved.variant]) {
      currentVariant = saved.variant;
    }

    variants.forEach((questions, variant) => {
      const stored = saved.attempts?.[variant];
      if (!stored) return;
      const attempt = attempts[variant];

      if (Number.isInteger(stored.position) && questions[stored.position]) {
        attempt.position = stored.position;
      }
      questions.forEach((question, index) => {
        const choices = stored.selections?.[index];
        if (!Array.isArray(choices)) return;
        const valid = choices.filter(choice => Number.isInteger(choice)
          && choice >= 0 && choice < question.choices.length);
        if (!valid.length) return;
        attempt.selections[index] = [...new Set(valid)];
        if (stored.checked?.[index] === true) attempt.checked[index] = true;
      });

      attempt.graded = stored.graded === true && Object.keys(attempt.selections).length > 0;
    });
  } catch {
    elements['storage-warning'].hidden = false;
  }
}

function persist() {
  try {
    localStorage.setItem(storageKey, JSON.stringify({ variant: currentVariant, attempts }));
  } catch {
    elements['storage-warning'].hidden = false;
  }
}

function getAttempt() {
  return attempts[currentVariant];
}

function getQuestions() {
  return variants[currentVariant];
}

function statusOf(attempt, question, index) {
  const selected = attempt.selections[index] ?? [];
  if (!selected.length) return 'unanswered';
  if (!attempt.graded && !attempt.checked[index]) return 'answered';
  const exactMatch = selected.length === question.correct.length
    && selected.every(choice => question.correct.includes(choice));
  return exactMatch ? 'correct' : 'incorrect';
}

const statusText = {
  unanswered: 'Без ответа',
  answered: 'Ответ сохранён',
  correct: 'Верно',
  incorrect: 'Есть ошибка',
};

function withCode(element, content) {
  const fragments = content.split(/\[\[(.*?)\]\]/);
  element.replaceChildren(...fragments.map((fragment, index) => {
    if (index % 2 === 0) return document.createTextNode(fragment);
    const code = document.createElement('code');
    code.textContent = fragment;
    return code;
  }));
}

function questionHeading(element, questionText) {
  const command = /^(.*команда:)\s+([^А-Яа-яЁё]+)$/i.exec(questionText);
  withCode(element, command ? command[1] + ' [[' + command[2] + ']]' : questionText);
}

function changeQuestion(index) {
  const attempt = getAttempt();
  if (!getQuestions()[index] || attempt.position === index) return;
  attempt.position = index;
  if (narrowLayout.matches) elements['question-navigation'].open = false;
  render();
  persist();
  elements['question-title'].focus();
}

function createJumpButtons() {
  jumpButtons = getQuestions().map((question, index) => {
    const button = document.createElement('button');
    button.type = 'button';
    button.className = 'jump';
    button.textContent = question.number;
    button.addEventListener('click', () => changeQuestion(index));
    return button;
  });
  elements['question-grid'].replaceChildren(...jumpButtons);
}

function renderChoices(question, selections, revealed) {
  const options = question.choices.map((choice, index) => {
    const checked = selections.includes(index);
    const correct = question.correct.includes(index);
    const letter = String.fromCharCode(97 + index);

    const row = document.createElement('label');
    row.className = 'choice';

    const box = document.createElement('input');
    box.type = 'checkbox';
    box.name = 'answer';
    box.value = index;
    box.checked = checked;
    const prefix = document.createElement('span');
    prefix.className = 'choice-letter';
    prefix.setAttribute('aria-hidden', 'true');
    prefix.textContent = letter + '.';

    const wording = document.createElement('span');
    wording.className = 'choice-text';
    if (/[А-Яа-яЁё]/.test(choice)) {
      wording.textContent = choice;
    } else {
      const code = document.createElement('code');
      code.textContent = choice;
      wording.append(code);
    }
    row.append(box, prefix, wording);

    if (revealed && (correct || checked)) {
      const status = document.createElement('span');
      status.className = 'choice-answer-status';
      row.dataset.result = correct ? 'correct' : 'incorrect';
      status.textContent = correct ? 'Правильный вариант' : 'Лишний вариант';
      row.append(status);
    }
    return row;
  });
  elements.choices.replaceChildren(...options);
}

function renderResults(statuses) {
  const completed = getAttempt().graded;
  elements.results.hidden = !completed;
  if (!completed) return;
  const correct = statuses.filter(status => status === 'correct').length;
  const mistakes = statuses.filter(status => status === 'incorrect').length;
  const skipped = statuses.length - correct - mistakes;
  elements.score.textContent = correct + ' из ' + statuses.length;
  elements['score-details'].textContent =
    'Верно — ' + correct + ' · С ошибкой — ' + mistakes + ' · Пропущено — ' + skipped;
  elements.review.hidden = mistakes === 0 && skipped === 0;
  elements.review.textContent = mistakes ? 'К первой ошибке' : 'К первому пропуску';
}

function render() {
  const questions = getQuestions();
  const attempt = getAttempt();
  const index = attempt.position;
  const question = questions[index];
  const selections = attempt.selections[index] ?? [];
  const statuses = questions.map((item, position) => statusOf(attempt, item, position));
  const status = statuses[index];
  const revealed = attempt.graded || attempt.checked[index] === true;
  const answered = Object.keys(attempt.selections).length;

  elements['question-number'].textContent = 'Вопрос ' + question.number + ' из ' + questions.length;
  elements['question-status'].textContent = statusText[status];
  questionHeading(elements['question-title'], question.question);
  elements.choices.disabled = attempt.graded;
  renderChoices(question, selections, revealed);

  elements.feedback.hidden = !revealed;
  if (revealed) {
    elements.feedback.dataset.result = status;
    elements['feedback-title'].textContent = statusText[status];
    withCode(elements.explanation, question.explanation);
    elements['key-note'].hidden = !question.note;
    elements['key-note'].textContent = question.note ?? '';
  }

  elements.previous.disabled = index === 0;
  elements.next.disabled = index === questions.length - 1;
  elements.check.hidden = attempt.graded;
  elements.check.disabled = !selections.length || revealed;
  elements.check.textContent = revealed ? 'Ответ проверен' : 'Проверить ответ';
  elements.finish.hidden = attempt.graded;
  elements.finish.disabled = answered === 0;
  elements.reset.disabled = answered === 0;
  elements.progress.max = questions.length;
  elements.progress.value = answered;
  elements['progress-count'].textContent = answered + ' / ' + questions.length;

  for (const button of elements.variants.querySelectorAll('[data-variant]')) {
    const variant = Number(button.dataset.variant);
    button.setAttribute('aria-pressed', String(currentVariant === variant));
    elements['variant-progress-' + variant].textContent =
      Object.keys(attempts[variant].selections).length + ' / ' + variants[variant].length;
  }

  jumpButtons.forEach((button, position) => {
    const questionNumber = questions[position].number;
    const questionStatus = statuses[position];
    button.dataset.status = questionStatus;
    button.setAttribute('aria-label', 'Вопрос ' + questionNumber + ' — ' + statusText[questionStatus]);
    button.title = statusText[questionStatus];
    if (index === position) button.setAttribute('aria-current', 'true');
    else button.removeAttribute('aria-current');
  });

  renderResults(statuses);
}

elements.variants.addEventListener('click', event => {
  const button = event.target.closest('[data-variant]');
  if (!button) return;
  const variant = Number(button.dataset.variant);
  if (currentVariant === variant) return;
  currentVariant = variant;
  createJumpButtons();
  render();
  persist();
  elements['question-title'].focus();
});

elements.choices.addEventListener('change', event => {
  if (getAttempt().graded || !event.target.matches('input[name="answer"]')) return;
  const { position, selections, checked } = getAttempt();
  const active = Number(event.target.value);
  const selected = [...elements.choices.querySelectorAll('input:checked')].map(box => Number(box.value));
  if (selected.length) selections[position] = selected;
  else delete selections[position];
  delete checked[position];
  render();
  elements.choices.querySelectorAll('input')[active].focus({ preventScroll: true });
  persist();
});

elements['answer-form'].addEventListener('submit', event => event.preventDefault());
elements.previous.addEventListener('click', () => changeQuestion(getAttempt().position - 1));
elements.next.addEventListener('click', () => changeQuestion(getAttempt().position + 1));
elements.check.addEventListener('click', () => {
  const attempt = getAttempt();
  if (!attempt.selections[attempt.position]?.length || attempt.graded) return;
  attempt.checked[attempt.position] = true;
  render();
  persist();
  elements['feedback-title'].focus({ preventScroll: true });
});

elements.finish.addEventListener('click', () => {
  const attempt = getAttempt();
  if (!Object.keys(attempt.selections).length) return;
  attempt.graded = true;
  render();
  persist();
  elements['results-title'].focus();
});

elements.resume.addEventListener('click', () => {
  getAttempt().graded = false;
  render();
  persist();
  elements['question-title'].focus();
});

elements.review.addEventListener('click', () => {
  const attempt = getAttempt();
  const statuses = getQuestions().map((question, index) => statusOf(attempt, question, index));
  const firstMistake = statuses.indexOf('incorrect');
  const target = firstMistake === -1 ? statuses.indexOf('unanswered') : firstMistake;
  if (target === attempt.position) elements['question-title'].focus();
  else changeQuestion(target);
});

elements.reset.addEventListener('click', () => {
  const dialog = elements['reset-dialog'];
  dialog.returnValue = 'cancel';
  dialog.showModal();
});
elements['reset-dialog'].addEventListener('close', event => {
  if (event.target.returnValue !== 'reset') return;
  attempts[currentVariant] = emptyAttempt();
  render();
  persist();
  elements['question-title'].focus();
});

restore();
elements['question-navigation'].open = !narrowLayout.matches;
createJumpButtons();
render();
elements.quiz.hidden = false;
