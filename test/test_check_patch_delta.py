"""用临时 Git 仓库验证审计边界，不改动源码检出。"""

from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import check_patch_delta as audit


class Layer237AuditTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        repo = patch.object(audit, "ROOT", root)
        repo.start()
        self.addCleanup(repo.stop)
        audit.git("init", "--quiet")
        audit.git("config", "core.autocrlf", "true")
        self.source = root / "td" / "sample.cpp"
        self.source.parent.mkdir()
        self.source.write_bytes(b"original\r\n")
        self.exports = root / "tdclientjson_export_list"
        self.exports.write_bytes(b"_export\r\n")
        audit.git("add", ".")
        self.commit()
        baseline = patch.object(audit, "REVIEWED_237", audit.git("ls-tree", "HEAD").splitlines())
        baseline.start()
        self.addCleanup(baseline.stop)

    def commit(self):
        audit.git("-c", "user.name=Test", "-c", "user.email=test@example.invalid",
                  "commit", "--no-gpg-sign", "-qm", "fixture")

    def test_crlf_and_modified_file(self):
        audit.check_layer237()
        self.source.write_bytes(b"changed\r\n")
        with self.assertRaisesRegex(SystemExit, "工作区"):
            audit.check_layer237()

    def test_deleted_export_list(self):
        self.exports.unlink()
        with self.assertRaisesRegex(SystemExit, "tdclientjson_export_list"):
            audit.check_layer237()

    def test_untracked_source(self):
        self.source.with_name("extra.cpp").touch()
        with self.assertRaisesRegex(SystemExit, "extra.cpp"):
            audit.check_layer237()

    def test_reverted_worktree_cannot_hide_staged_or_committed_export(self):
        self.exports.write_bytes(b"_unexpected\r\n")
        audit.git("add", "tdclientjson_export_list")
        self.exports.write_bytes(b"_export\r\n")
        with self.assertRaisesRegex(SystemExit, "暂存区"):
            audit.check_layer237()
        self.commit()
        with self.assertRaisesRegex(SystemExit, "源码树或 C 导出表"):
            audit.check_layer237()


if __name__ == "__main__":
    unittest.main()
