#!/usr/bin/env python3
import os
import sys
import stat
import gzip
import shutil
import tarfile
import zipfile
import tempfile
from pathlib import Path, PurePosixPath

MAX_TOTAL = 512 * 1024 * 1024
MAX_FILES = 10000
MAX_SINGLE_GZ = 64 * 1024 * 1024

def safe_name(name):
    p = PurePosixPath(name.replace("\\", "/"))
    return not p.is_absolute() and all(x not in ("..", "") for x in p.parts)

def copy_limited(src, dst, limit, total):
    copied = 0
    with open(dst, "wb") as out:
        while True:
            chunk = src.read(1024 * 1024)
            if not chunk:
                break
            copied += len(chunk)
            total[0] += len(chunk)
            if copied > limit or total[0] > MAX_TOTAL:
                raise ValueError("Arquivo excede o limite de extração.")
            out.write(chunk)

def extract_tar(archive, root):
    total = [0]
    count = 0
    links = {}

    with tarfile.open(archive, "r:*") as tf:
        for member in tf:
            if not safe_name(member.name):
                raise ValueError("Caminho perigoso encontrado no TAR.")

            target = root.joinpath(*PurePosixPath(member.name).parts)

            if member.isdir():
                target.mkdir(parents=True, exist_ok=True)
                continue

            if member.issym():
                link = member.linkname
                if not link or PurePosixPath(link).is_absolute():
                    raise ValueError("Link absoluto rejeitado.")
                links[member.name] = link
                count += 1
                continue

            if member.islnk():
                raise ValueError("Link rígido não é permitido neste pacote.")

            if not member.isfile():
                raise ValueError("O TAR contém arquivo especial.")

            count += 1
            if count > MAX_FILES:
                raise ValueError("Quantidade excessiva de arquivos.")
            if member.size < 0 or total[0] + member.size > MAX_TOTAL:
                raise ValueError("Tamanho excessivo no TAR.")

            target.parent.mkdir(parents=True, exist_ok=True)
            stream = tf.extractfile(member)
            if stream is None:
                raise ValueError("Não foi possível ler arquivo do TAR.")
            copy_limited(stream, target, MAX_TOTAL, total)

    # Materializa aliases somente quando apontam para arquivos internos.
    def resolve_link(name, seen):
        if name in seen:
            raise ValueError("Ciclo de links detectado.")
        seen = seen | {name}

        link = links[name]
        normalized = Path(os.path.normpath(
            os.path.join(os.path.dirname(name), link)
        )).as_posix()

        if normalized == ".." or normalized.startswith("../") or normalized.startswith("/"):
            raise ValueError("Link tenta sair da pasta do tema.")

        if normalized in links:
            return resolve_link(normalized, seen)

        destination = root.joinpath(*PurePosixPath(normalized).parts)
        if not destination.is_file() or destination.is_symlink():
            raise ValueError("Link aponta para destino inexistente ou não regular.")

        return destination

    for name in links:
        destination = root.joinpath(*PurePosixPath(name).parts)
        destination.parent.mkdir(parents=True, exist_ok=True)
        source = resolve_link(name, set())
        shutil.copyfile(source, destination)

def extract_zip(archive, root):
    total = [0]
    count = 0
    with zipfile.ZipFile(archive) as zf:
        for item in zf.infolist():
            if not safe_name(item.filename):
                raise ValueError("Caminho perigoso encontrado no ZIP.")
            mode = item.external_attr >> 16
            if stat.S_ISLNK(mode) or (
                mode and not (stat.S_ISREG(mode) or stat.S_ISDIR(mode))
            ):
                raise ValueError("O ZIP contém links ou arquivos especiais.")
            count += 1
            if count > MAX_FILES:
                raise ValueError("Quantidade excessiva de arquivos.")
            target = root.joinpath(*PurePosixPath(item.filename).parts)
            if item.is_dir():
                target.mkdir(parents=True, exist_ok=True)
            else:
                if item.file_size > MAX_TOTAL or total[0] + item.file_size > MAX_TOTAL:
                    raise ValueError("Tamanho excessivo no ZIP.")
                target.parent.mkdir(parents=True, exist_ok=True)
                with zf.open(item) as stream:
                    copy_limited(stream, target, MAX_TOTAL, total)

def find_theme(root):
    candidates = [
        p for p in root.rglob("cursors")
        if p.is_dir() and not p.is_symlink()
    ]
    if not candidates:
        return None
    candidates.sort(key=lambda p: len(p.parts))
    return candidates[0].parent

def main():
    if len(sys.argv) != 3:
        raise ValueError("Argumentos inválidos.")

    archive = Path(sys.argv[1]).resolve(strict=True)
    icons = Path(sys.argv[2]).expanduser()
    icons.mkdir(parents=True, exist_ok=True)
    icons = icons.resolve()

    if not archive.is_file():
        raise ValueError("O arquivo selecionado não existe.")

    name = archive.name
    lower = name.lower()

    with tempfile.TemporaryDirectory(prefix="coinarea-extract-") as temp:
        root = Path(temp) / "extraido"
        root.mkdir()
        single_gz = False

        if lower.endswith((".tar.gz", ".tgz", ".tar")):
            extract_tar(archive, root)
        elif lower.endswith(".zip"):
            extract_zip(archive, root)
        elif lower.endswith(".gz"):
            single_gz = True
            cursor_name = name[:-3]
            if not cursor_name or cursor_name in (".", ".."):
                raise ValueError("Nome de cursor inválido.")
            cursor_dir = root / "tema" / "cursors"
            cursor_dir.mkdir(parents=True)
            with gzip.open(archive, "rb") as stream:
                copy_limited(stream, cursor_dir / cursor_name,
                             MAX_SINGLE_GZ, [0])
            (root / "tema" / "index.theme").write_text(
                "[Icon Theme]\nName=Tema importado pelo COIN AREA\n"
                "Comment=Tema de cursor importado\n"
                "Inherits=Adwaita\n"
            )
        else:
            raise ValueError("Formato não suportado.")

        theme = root / "tema" if single_gz else find_theme(root)
        if theme is None:
            raise ValueError("Não foi encontrada uma pasta 'cursors' no arquivo.")

        cursor_dir = theme / "cursors"
        files = [
            p for p in cursor_dir.iterdir()
            if p.is_file() and not p.is_symlink()
        ]
        if not files:
            raise ValueError("A pasta cursors está vazia.")

        base = archive.name
        for suffix in (".tar.gz", ".tgz", ".tar", ".zip", ".gz"):
            if base.lower().endswith(suffix):
                base = base[:-len(suffix)]
                break
        if not base:
            base = "Tema-importado"

        # Nome seguro para diretório.
        base = "".join(c if c.isalnum() or c in "-_ ." else "_" for c in base)
        base = base.strip(" .") or "Tema-importado"

        destination = icons / base
        n = 2
        while destination.exists():
            destination = icons / f"{base}-{n}"
            n += 1

        staging = icons / f".coinarea-import-{os.getpid()}"
        if staging.exists():
            shutil.rmtree(staging)

        try:
            shutil.copytree(theme, staging, symlinks=False)
            if not (staging / "cursors").is_dir():
                raise ValueError("A estrutura do tema ficou inválida.")
            os.rename(staging, destination)
        except Exception:
            if staging.exists():
                shutil.rmtree(staging, ignore_errors=True)
            raise

        print(f"OK\t{destination.name}\t{len(files)}")

if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        print(f"ERRO: {exc}", file=sys.stderr)
        sys.exit(1)
