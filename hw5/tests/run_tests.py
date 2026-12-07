import re
import socket
import subprocess
import tempfile
import time
from pathlib import Path


BIN = Path(__file__).resolve().parents[1] / "bin"
IP = "127.0.0.1"


def udp_socket():
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.bind((IP, 0))
    return sock


class Session:
    def __init__(self, path, *options):
        self.path = path
        self.processes = {}
        with udp_socket() as sock:
            self.port = sock.getsockname()[1]
        self.table = self.start("table", "table", *options)

    def start(self, name, program, *args, port=None):
        with (self.path / name).open("wb") as log:
            command = [BIN / program, IP, str(port or self.port), *map(str, args)]
            process = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT)
        self.processes[name] = process
        return process

    def philosopher(self, number, think, eat):
        return self.start(f"p{number}", "philosopher", number, "-t", think, "-e", eat)

    def log(self, name):
        return (self.path / name).read_text(encoding="utf-8", errors="replace")

    def wait_log(self, name, text):
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            if text in self.log(name):
                return
            time.sleep(0.01)
        raise AssertionError(f"{name}: нет строки {text!r}")

    def __enter__(self):
        return self

    def __exit__(self, kind, error, trace):
        for name, process in self.processes.items():
            if process.poll() is None:
                process.kill()
            process.wait()
            if error:
                print(name, self.log(name)[-1000:])


def check_forks(log, n, cycles):
    owners = [-1] * n
    meals = [0] * n
    queue = []
    for line in log.splitlines():
        match = re.search(r"Философ (\d+): (просит|получил|освободил) вилки (\d+) и (\d+)", line)
        if not match:
            continue
        i, action, left, right = match.groups()
        i, left, right = int(i), int(left), int(right)
        assert (left, right) == (i, (i + 1) % n)
        if action == "просит":
            assert i not in queue
            queue.append(i)
        elif action == "получил":
            assert queue.pop(0) == i
            assert owners[left] == owners[right] == -1
            owners[left] = owners[right] = i
        else:
            assert owners[left] == owners[right] == i
            owners[left] = owners[right] = -1
            meals[i] += 1
    assert not queue and owners == [-1] * n and meals == [cycles] * n


def drop_first_result(sock, port):
    server = (IP, port)
    client = None
    lost = None
    sock.settimeout(4)
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        data, address = sock.recvfrom(1024)
        if address != server:
            client = address
            sock.sendto(data, server)
        else:
            if data.startswith(b"X"):
                if lost is None:
                    lost = data
                    continue
                assert data == lost
                sock.sendto(data, client)
                return
            sock.sendto(data, client)
    raise AssertionError("Стол не повторил итог")


def normal(path):
    with Session(path, "-n", 4, "-c", 2) as run:
        run.wait_log("table", "Стол готов")
        first = run.start("first", "observer")
        second = run.start("second", "observer")
        for name in ("first", "second"):
            run.wait_log(name, "ожидаем участников")
        workers = [run.philosopher(i, "15-25", "180-200") for i in range(4)]
        run.wait_log("second", "начал есть")
        run.wait_log("first", "начал есть")
        second.terminate()
        second.wait(timeout=3)

        with udp_socket() as relay:
            third = run.start("third", "observer", port=relay.getsockname()[1])
            drop_first_result(relay, run.port)
            for process in [first, third, run.table, *workers]:
                assert process.wait(timeout=5) == 0

        result = "Итог: завершили 4/4, всего приёмов пищи 8, код 0"
        assert result in run.log("first")
        assert "моделирование идёт" in run.log("third")
        assert run.log("third").count(result) == 1
        check_forks(run.log("table"), 4, 2)
        print("FIFO, две вилки, переподключение и потеря первого итога — OK")


def vanished(path):
    with Session(path, "-n", 2, "-c", 1) as run:
        run.wait_log("table", "Стол готов")
        first = run.philosopher(0, 60000, 40)
        second = run.philosopher(1, 0, 40)
        run.wait_log("p0", "размышляет")
        first.kill()
        first.wait(timeout=3)
        assert second.wait(timeout=3) == 0
        assert run.table.wait(timeout=8) == 5
        assert "Философ 0: перестал отвечать" in run.log("table")
        assert "завершили 1/2, всего приёмов пищи 1, код 5" in run.log("table")
        print("Пропажа философа при пустой очереди и без -T — OK")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        normal(Path(directory))
        vanished(Path(directory))
