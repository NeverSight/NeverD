"""Supply both unmodified historical builds with their original, digest-pinned release source."""
from hashlib import sha256
from io import BytesIO
from pathlib import Path
import sys
from tarfile import open as open_tar
from urllib.error import URLError
from urllib.request import Request, urlopen

digest = "d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d"
urls = (
    "https://api.github.com/repos/nlohmann/json/releases/assets/137901898",
    "https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz",
)
destination = Path(sys.argv[1]).absolute()
destination.mkdir()
for url in urls:
    request = Request(url, headers={"Accept": "application/octet-stream", "Cache-Control": "no-cache"})
    try:
        with urlopen(request, timeout=60) as response:
            raw = response.read(110989)
        break
    except URLError:
        if url == urls[-1]:
            raise RuntimeError("The pinned JSON source was unavailable from both upstream endpoints") from None
if len(raw) != 110988 or sha256(raw).hexdigest() != digest:
    raise ValueError("Unexpected JSON release archive")
with open_tar(fileobj=BytesIO(raw), mode="r:xz") as archive:
    archive.extractall(destination, filter="data")
paths = [p for p in destination.rglob("CMakeLists.txt") if (p.parent / "include/nlohmann/json.hpp").is_file()]
if len(paths) != 1:
    raise ValueError("The pinned archive does not contain the expected CMake source")
print(paths[0].parent.as_posix())
