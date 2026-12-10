const button = document.querySelector('button');
const output = document.querySelector('output');

button.addEventListener('click', async () => {
  button.disabled = true;
  output.textContent = '等待扩展后台…';
  try {
    const message = {operation: button.id};
    if (button.id === 'write') {
      message.value = crypto.randomUUID();
    }
    const reply = await chrome.runtime.sendMessage(message);
    if (reply.error) {
      throw new Error(reply.error);
    }
    const {testValue} = await chrome.storage.local.get('testValue');
    if (!testValue) {
      throw new Error('请先在扩展弹窗写入测试值');
    }
    if (reply.value !== testValue ||
        (button.id === 'write' && message.value !== testValue)) {
      throw new Error('页面与后台读回的测试值不一致');
    }
    output.textContent = `PASS ${testValue}`;
  } catch (error) {
    output.textContent = `FAIL ${error.message}`;
  } finally {
    button.disabled = false;
  }
});
