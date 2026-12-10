chrome.runtime.onMessage.addListener((message, sender, sendResponse) => {
  const write = message.operation === 'write' &&
      sender.url === chrome.runtime.getURL('popup.html') &&
      typeof message.value === 'string';
  const read = message.operation === 'read' &&
      sender.url === chrome.runtime.getURL('options.html');
  if (sender.id !== chrome.runtime.id || (!write && !read)) {
    return false;
  }

  async function handleMessage() {
    if (write) {
      await chrome.storage.local.set({testValue: message.value});
    }
    const {testValue} = await chrome.storage.local.get('testValue');
    return {value: testValue};
  }

  handleMessage().then(sendResponse, error => sendResponse({error: error.message}));
  return true;
});
