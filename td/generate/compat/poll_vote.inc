// 223 给出 options 和 qts，没有位置。这里没有对应的投票，不能将字节解释为下标。
// 保留所有原始选项。PollManager 会忽略缺少位置的非空选择，不会产生撤票通知。
res->positions_.clear();
