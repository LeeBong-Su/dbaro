-- 데이터 비교 테스트용 두 데이터베이스 (MySQL·MariaDB, root로 실행한다). 엔진 테스트(RealDbTest.dataCompareRoundTrip)가 시작할 때 다시 만든다.
-- dbaro_dc_src(원본)와 dbaro_dc_dst(대상)의 행이 일부러 다르다:
--   dept·emp·emp_role·codes·lobs: 원본에만·대상에만·값이 다른 행 / same_t: 같음 / nokey_log: 키 없음(같은 행 여럿·NULL, 모든 컬럼으로 짝짓는다) / only_src: 원본에만
-- codes는 원본 키가 utf8mb4_bin, 대상 키가 기본(대소문자 무시) 콜레이션이라 두 쪽의 정렬 순서가 다르다.
DROP DATABASE IF EXISTS dbaro_dc_src;
DROP DATABASE IF EXISTS dbaro_dc_dst;
CREATE DATABASE dbaro_dc_src CHARACTER SET utf8mb4;
CREATE DATABASE dbaro_dc_dst CHARACTER SET utf8mb4;

-- 원본 ------------------------------------------------------------------

CREATE TABLE dbaro_dc_src.dept (
  id   int PRIMARY KEY,
  name varchar(40) NOT NULL
);
CREATE TABLE dbaro_dc_src.emp (
  id      int AUTO_INCREMENT PRIMARY KEY,
  dept_id int,
  ename   varchar(40) NOT NULL,
  note    varchar(200),
  sal     decimal(9,2),
  bonus   decimal(11,2) AS (sal * 2) VIRTUAL,
  hired   date,
  updated datetime(6),
  seen    timestamp(3) NULL,
  active  tinyint(1),
  email   varchar(100),
  CONSTRAINT emp_dept_fk FOREIGN KEY (dept_id) REFERENCES dbaro_dc_src.dept (id)
);
CREATE TABLE dbaro_dc_src.emp_role (
  emp_id int,
  role   varchar(20),
  PRIMARY KEY (emp_id, role),
  CONSTRAINT emp_role_emp_fk FOREIGN KEY (emp_id) REFERENCES dbaro_dc_src.emp (id)
);
CREATE TABLE dbaro_dc_src.codes (code varchar(10) COLLATE utf8mb4_bin PRIMARY KEY, label varchar(40));
CREATE TABLE dbaro_dc_src.lobs (id int PRIMARY KEY, data longblob, body mediumtext, tag varbinary(16));
CREATE TABLE dbaro_dc_src.same_t (id int PRIMARY KEY, v varchar(10));
CREATE TABLE dbaro_dc_src.nokey_log (line varchar(100), n int);
CREATE TABLE dbaro_dc_src.only_src (id int PRIMARY KEY);

INSERT INTO dbaro_dc_src.dept VALUES (10, 'Sales'), (20, 'R&D'), (30, 'Ops');

INSERT INTO dbaro_dc_src.emp (id, dept_id, ename, note, sal, hired, updated, seen, active, email) VALUES
  (1, 10, 'Kim', 'same', 1000, '2020-01-01', '2024-01-01 09:00:00.123456', '2024-01-01 09:00:00.5', 1, 'kim@example.com'),
  (2, 20, 'Lee', NULL, 2500.5, '2021-02-03', NULL, NULL, 0, NULL),
  (3, 20, 'Park', 'O''Brien \\ back\n줄바꿈 😀', 3000, NULL, NULL, NULL, NULL, NULL),
  (4, 30, 'Choi', 'new', 4000, '2023-03-03', '2024-02-02 10:00:00', NULL, 1, NULL),
  (5, 10, 'Jung', NULL, 5000, NULL, NULL, NULL, 1, NULL);

INSERT INTO dbaro_dc_src.emp_role VALUES (1, 'Admin'), (1, '_x'), (1, 'z'), (2, 'B'), (2, '한글');

INSERT INTO dbaro_dc_src.codes VALUES ('a1', 'a one'), ('B2', 'b two'), ('_c', 'under'), ('Ä', 'umlaut'), ('가', 'ga'), ('Z9', 'zed');

INSERT INTO dbaro_dc_src.lobs VALUES (1, UNHEX(REPEAT('78', 1500)), REPEAT('나', 5000), UNHEX('00FF'));
INSERT INTO dbaro_dc_src.lobs VALUES (2, UNHEX('DEADBEEF'), 'short', NULL);

INSERT INTO dbaro_dc_src.same_t VALUES (1, 'x'), (2, 'y');
INSERT INTO dbaro_dc_src.nokey_log VALUES ('line 1', 1), ('dup', 2), ('dup', 2), ('dup', 2), (NULL, 3), ('nul', NULL);
INSERT INTO dbaro_dc_src.only_src VALUES (1);

-- 대상 ------------------------------------------------------------------

CREATE TABLE dbaro_dc_dst.dept (
  id   int PRIMARY KEY,
  name varchar(40) NOT NULL
);
CREATE TABLE dbaro_dc_dst.emp (
  id      int AUTO_INCREMENT PRIMARY KEY,
  dept_id int,
  ename   varchar(40) NOT NULL,
  note    varchar(200),
  sal     decimal(9,2),
  bonus   decimal(11,2) AS (sal * 3) VIRTUAL,
  hired   date,
  updated datetime(6),
  seen    timestamp(3) NULL,
  active  tinyint(1),
  legacy  varchar(10),
  CONSTRAINT emp_dept_fk FOREIGN KEY (dept_id) REFERENCES dbaro_dc_dst.dept (id)
);
CREATE TABLE dbaro_dc_dst.emp_role (
  emp_id int,
  role   varchar(20),
  PRIMARY KEY (emp_id, role),
  CONSTRAINT emp_role_emp_fk FOREIGN KEY (emp_id) REFERENCES dbaro_dc_dst.emp (id)
);
CREATE TABLE dbaro_dc_dst.codes (code varchar(10) PRIMARY KEY, label varchar(40));
CREATE TABLE dbaro_dc_dst.lobs (id int PRIMARY KEY, data longblob, body mediumtext, tag varbinary(16));
CREATE TABLE dbaro_dc_dst.same_t (id int PRIMARY KEY, v varchar(10));
CREATE TABLE dbaro_dc_dst.nokey_log (line varchar(100), n int);

INSERT INTO dbaro_dc_dst.dept VALUES (10, 'Sales'), (20, 'Research'), (40, 'Legacy');

INSERT INTO dbaro_dc_dst.emp (id, dept_id, ename, note, sal, hired, updated, seen, active, legacy) VALUES
  (1, 10, 'Kim', 'same', 1000.00, '2020-01-01', '2024-01-01 09:00:00.123456', '2024-01-01 09:00:00.5', 1, 'x'),
  (2, 20, 'Lee2', NULL, 2400, '2021-02-03', NULL, NULL, 0, NULL),
  (3, 20, 'Park', 'old', 3000, NULL, NULL, NULL, NULL, NULL),
  (5, 10, 'Jung', NULL, 5000, '2022-05-05', NULL, NULL, 1, NULL),
  (6, 40, 'Old', NULL, 600, NULL, NULL, NULL, 0, NULL);

INSERT INTO dbaro_dc_dst.emp_role VALUES (1, 'Admin'), (1, 'b'), (2, 'B'), (2, '한글');

INSERT INTO dbaro_dc_dst.codes VALUES ('a1', 'a one'), ('B2', 'b two'), ('_c', 'under'), ('Ä', 'old umlaut'), ('나', 'na');

INSERT INTO dbaro_dc_dst.lobs VALUES (1, UNHEX('00'), 'old', UNHEX('00FF'));

INSERT INTO dbaro_dc_dst.same_t VALUES (1, 'x'), (2, 'y');
INSERT INTO dbaro_dc_dst.nokey_log VALUES ('line 2', 1), ('dup', 2), ('dup', 2), (NULL, 3), ('nul', NULL), ('gone', NULL), ('gone', NULL);
