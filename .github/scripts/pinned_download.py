"""Download one pinned archive, trying again after a transient network error."""

import http.client
from pathlib import Path
import shutil
import time
import urllib.request

ATTEMPTS = 3
RETRY_SECONDS = 10


def download(url: str, target: Path, *, opener=None, sleep=time.sleep) -> None:
    """Write ``url`` to ``target``. The caller verifies the pinned SHA-256."""
    fetch = urllib.request.urlopen if opener is None else opener
    for attempt in range(1, ATTEMPTS + 1):
        try:
            with fetch(url, timeout=120) as response, target.open("wb") as output:
                shutil.copyfileobj(response, output, 1024 * 1024)
                # A connection that closes early ends the copy without an error.
                if getattr(response, "length", None):
                    raise OSError(f"connection closed {response.length} bytes early")
            return
        except (OSError, http.client.HTTPException) as error:
            print(f"Download attempt {attempt} of {ATTEMPTS} failed: {error}", flush=True)
            if attempt == ATTEMPTS:
                raise
            sleep(RETRY_SECONDS)
