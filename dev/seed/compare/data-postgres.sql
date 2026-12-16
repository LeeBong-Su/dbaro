-- 데이터 비교 테스트용 두 스키마. 엔진 테스트(RealDbTest.dataCompareRoundTrip)가 시작할 때 다시 만든다.
-- dbaro_dc_src(원본)와 dbaro_dc_dst(대상)의 행이 일부러 다르다:
--   dept·emp·emp_role·codes·lobs: 원본에만·대상에만·값이 다른 행 / same_t: 같음 / nokey_log: 키 없음(같은 행 여럿·NULL, 모든 컬럼으로 짝짓는다) / only_src: 원본에만
-- codes는 대상 키의 콜레이션이 "C"라 두 쪽 DB의 정렬 순서가 다르다.
DROP SCHEMA IF EXISTS dbaro_dc_src CASCADE;
DROP SCHEMA IF EXISTS dbaro_dc_dst CASCADE;
CREATE SCHEMA dbaro_dc_src;
CREATE SCHEMA dbaro_dc_dst;

-- 원본 ------------------------------------------------------------------

CREATE TABLE dbaro_dc_src.dept (
  id   integer PRIMARY KEY,
  name varchar(40) NOT NULL
);
CREATE TABLE dbaro_dc_src.emp (
  id      integer GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
  dept_id integer REFERENCES dbaro_dc_src.dept (id),
  ename   varchar(40) NOT NULL,
  note    varchar(200),
  sal     numeric(9,2),
  bonus   numeric GENERATED ALWAYS AS (sal * 2) STORED,
  hired   date,
  updated timestamp(6),
  seen    timestamptz(3),
  active  boolean,
  email   varchar(100)
);
CREATE TABLE dbaro_dc_src.emp_role (
  emp_id integer REFERENCES dbaro_dc_src.emp (id),
  role   varchar(20),
  PRIMARY KEY (emp_id, role)
);
CREATE TABLE dbaro_dc_src.codes (code varchar(10) PRIMARY KEY, label varchar(40));
CREATE TABLE dbaro_dc_src.lobs (id integer PRIMARY KEY, data bytea, body text, tag bytea);
CREATE TABLE dbaro_dc_src.same_t (id integer PRIMARY KEY, v varchar(10));
CREATE TABLE dbaro_dc_src.nokey_log (line varchar(100), n integer);
CREATE TABLE dbaro_dc_src.only_src (id integer PRIMARY KEY);

INSERT INTO dbaro_dc_src.dept VALUES (10, 'Sales'), (20, 'R&D'), (30, 'Ops');

INSERT INTO dbaro_dc_src.emp (id, dept_id, ename, note, sal, hired, updated, seen, active, email) OVERRIDING SYSTEM VALUE VALUES
  (1, 10, 'Kim', 'same', 1000, '2020-01-01', '2024-01-01 09:00:00.123456', '2024-01-01 09:00:00.5+09', true, 'kim@example.com'),
  (2, 20, 'Lee', NULL, 2500.5, '2021-02-03', NULL, NULL, false, NULL),
  (3, 20, 'Park', E'O''Brien \\ back\n줄바꿈 😀', 3000, NULL, NULL, NULL, NULL, NULL),
  (4, 30, 'Choi', 'new', 4000, '2023-03-03', '2024-02-02 10:00:00', NULL, true, NULL),
  (5, 10, 'Jung', NULL, 5000, NULL, NULL, NULL, true, NULL);

INSERT INTO dbaro_dc_src.emp_role VALUES (1, 'Admin'), (1, '_x'), (1, 'z'), (2, 'B'), (2, '한글');

INSERT INTO dbaro_dc_src.codes VALUES ('a1', 'a one'), ('A1', 'A one'), ('B2', 'b two'), ('_c', 'under'), ('Ä', 'umlaut'), ('가', 'ga'), ('Z9', 'zed');

INSERT INTO dbaro_dc_src.lobs VALUES (1, decode(repeat('78', 1500), 'hex'), repeat('나', 5000), decode('00ff', 'hex'));
INSERT INTO dbaro_dc_src.lobs VALUES (2, decode('deadbeef', 'hex'), 'short', NULL);

INSERT INTO dbaro_dc_src.same_t VALUES (1, 'x'), (2, 'y');
INSERT INTO dbaro_dc_src.nokey_log VALUES ('line 1', 1), ('dup', 2), ('dup', 2), ('dup', 2), (NULL, 3), ('nul', NULL);
INSERT INTO dbaro_dc_src.only_src VALUES (1);

-- 대상 ------------------------------------------------------------------

CREATE TABLE dbaro_dc_dst.dept (
  id   integer PRIMARY KEY,
  name varchar(40) NOT NULL
);
CREATE TABLE dbaro_dc_dst.emp (
  id      integer GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
  dept_id integer REFERENCES dbaro_dc_dst.dept (id),
  ename   varchar(40) NOT NULL,
  note    varchar(200),
  sal     numeric(9,2),
  bonus   numeric GENERATED ALWAYS AS (sal * 3) STORED,
  hired   date,
  updated timestamp(6),
  seen    timestamptz(3),
  active  boolean,
  legacy  varchar(10)
);
CREATE TABLE dbaro_dc_dst.emp_role (
  emp_id integer REFERENCES dbaro_dc_dst.emp (id),
  role   varchar(20),
  PRIMARY KEY (emp_id, role)
);
CREATE TABLE dbaro_dc_dst.codes (code varchar(10) COLLATE "C" PRIMARY KEY, label varchar(40));
CREATE TABLE dbaro_dc_dst.lobs (id integer PRIMARY KEY, data bytea, body text, tag bytea);
CREATE TABLE dbaro_dc_dst.same_t (id integer PRIMARY KEY, v varchar(10));
CREATE TABLE dbaro_dc_dst.nokey_log (line varchar(100), n integer);

INSERT INTO dbaro_dc_dst.dept VALUES (10, 'Sales'), (20, 'Research'), (40, 'Legacy');

INSERT INTO dbaro_dc_dst.emp (id, dept_id, ename, note, sal, hired, updated, seen, active, legacy) OVERRIDING SYSTEM VALUE VALUES
  (1, 10, 'Kim', 'same', 1000.00, '2020-01-01', '2024-01-01 09:00:00.123456', '2024-01-01 00:00:00.5+00', true, 'x'),
  (2, 20, 'Lee2', NULL, 2400, '2021-02-03', NULL, NULL, false, NULL),
  (3, 20, 'Park', 'old', 3000, NULL, NULL, NULL, NULL, NULL),
  (5, 10, 'Jung', NULL, 5000, '2022-05-05', NULL, NULL, true, NULL),
  (6, 40, 'Old', NULL, 600, NULL, NULL, NULL, false, NULL);

INSERT INTO dbaro_dc_dst.emp_role VALUES (1, 'Admin'), (1, 'b'), (2, 'B'), (2, '한글');

INSERT INTO dbaro_dc_dst.codes VALUES ('a1', 'a one'), ('A1', 'A one'), ('B2', 'b two'), ('_c', 'under'), ('Ä', 'old umlaut'), ('나', 'na');

INSERT INTO dbaro_dc_dst.lobs VALUES (1, decode('00', 'hex'), 'old', decode('00ff', 'hex'));

INSERT INTO dbaro_dc_dst.same_t VALUES (1, 'x'), (2, 'y');
INSERT INTO dbaro_dc_dst.nokey_log VALUES ('line 2', 1), ('dup', 2), ('dup', 2), (NULL, 3), ('nul', NULL), ('gone', NULL), ('gone', NULL);
