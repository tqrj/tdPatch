// 227 的编号可选。缺失时沿用 TDLib 的空值 0，仍是待审批，不从 URL 推断编号。
if (old.webview_->flags_ & webViewResultUrl::QUERY_ID_MASK) {
  res->query_id_ = old.webview_->query_id_;
}
