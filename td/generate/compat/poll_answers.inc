// 223 的正确答案是任意字节串，237 改为从 0 开始的下标。
// 仅 pollAnswer 有可匹配的标识。遇到重复标识后，任何一次出现都不再能唯一定位。
if (!old.correct_answers_.empty()) {
  std::map<Slice, int32> positions;
  for (size_t i = 0; i < res->poll_->answers_.size(); ++i) {
    const auto &choice = res->poll_->answers_[i];
    if (choice->get_id() != pollAnswer::ID) {
      continue;
    }
    auto option = static_cast<const pollAnswer &>(*choice).option_.as_slice();
    if (option.empty()) {
      continue;
    }
    auto inserted = positions.emplace(option, static_cast<int32>(i));
    if (!inserted.second) {
      inserted.first->second = -1;
    }
  }
  for (const auto &answer : old.correct_answers_) {
    auto it = positions.find(answer.as_slice());
    if (it != positions.end() && it->second >= 0) {
      res->correct_answers_.push_back(it->second);
      positions.erase(it);  // 同一选项只能计入一次
      res->flags_ |= 1;
    }
  }
}
