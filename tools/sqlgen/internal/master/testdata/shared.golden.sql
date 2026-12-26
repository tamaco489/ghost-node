-- tools/sqlgen が db/master/ の CSV から生成したファイル。直接編集しない。

INSERT INTO raids (id, name, initial_max_hp, max_hp, current_hp, status, defeated_at, defeated_by_user_id) VALUES
  (1, '氷の巨竜', 10000000, 10000000, 10000000, 'active', NULL, NULL),
  (2, '炎''s 巨人 \ :name', 1, 1, 1, 'active', NULL, NULL);

INSERT INTO guilds (id, name, capacity, member_count, initial_shared_coins, shared_coins) VALUES
  (1, 'はじまりの
騎士団', 30, 0, 0, 0),
  (6, '大陸連合', 50000, 0, 150000, 150000);
