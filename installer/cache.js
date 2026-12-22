// The newest finished build, kept in this browser so that a second install does not build again. Only a convenience:
// without storage, or without room, every call still answers.
const DATABASE = 'ac6-installer', STORE = 'builds';

export const cacheKey = ({ payload, toolchain, xex, xexp }) => [payload, toolchain, xex, xexp].join(' ');

export async function getCached(key, storage = globalThis.indexedDB) {
  try {
    return await within(storage, 'readonly', (store) => store.get(key)) ?? null;
  } catch {
    return null;
  }
}

// `files`: Map of path -> bytes.
export async function putCached(key, files, storage = globalThis.indexedDB) {
  try {
    await within(storage, 'readwrite', (store) => { store.clear(); return store.put(files, key); });
  } catch { /* the build itself is not affected */ }
}

function within(storage, mode, action) {
  return new Promise((resolve, reject) => {
    const opening = storage.open(DATABASE, 1);
    opening.onupgradeneeded = () => opening.result.createObjectStore(STORE);
    opening.onerror = () => reject(opening.error);
    opening.onsuccess = () => {
      const database = opening.result, transaction = database.transaction(STORE, mode);
      const request = action(transaction.objectStore(STORE));
      transaction.oncomplete = () => { database.close(); resolve(request.result); };
      transaction.onerror = transaction.onabort = () => { database.close(); reject(transaction.error); };
    };
  });
}
