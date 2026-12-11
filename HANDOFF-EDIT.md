# PDFer 编辑模块交接

`EDIT/PdfEditSession` 管理 MuPDF 文档、权限、原生编辑、批注、快照与副本保存。
页面管理在 PageManagerDialog，批注列表在 PdfAnnotationPanel，工作区负责切换与保存提示。

保持下列行为：

- 复制/页面编辑/批注权限分别检查；有签名限制的文档避免完整改写。
- 插入与合并的复制权限 API 在受保护的 try 中读取，业务拒绝在块外返回。
- 失败不得覆盖原件或已有目标；失败后会话和撤销状态仍应可用。
- 快照和加密副本使用 PDF_ENCRYPT_KEEP，撤销使用原密码重新认证。
- 旋转、裁剪、重排、链接与批注需做保存往返和坐标回归。
- GUI 测试驱动真实工作区与对话框；测试自动化不能改写用户文件关联。

`tests/pdf_edit_tests.cpp`、`tests/edit_gui_tests.cpp` 是原生回归入口。
当前跨平台发行状态与尚未执行的实机测试见 PROFESSIONAL_REVIEW.md。
