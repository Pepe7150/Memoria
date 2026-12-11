% =========================================================================
% EXPORTADOR OFFLINE v2: MATRICES KALMAN (14 ESTADOS) Y LUT 3D EN U [m/s]
% Genera automaticamente la cabecera C++ 'kalman_lut_data.h' para ESP32
% =========================================================================
clc; clear; close all;

% 1. Cargar parametros fisicos y calcular matrices discretas a 1000 Hz
run('paso1_parametros_sistema.m');
fs_kf  = 1000;
dt_kf  = 1 / fs_kf;
fs_sim = 5000;
dt_sim = 1 / fs_sim;
run('paso3_modelo_y_kalman.m');

% 2. Cargar y ordenar la malla 3D de lut_cargas.csv (7 x 5 x 13 = 455 nodos)
tab = readmatrix('lut_cargas.csv', 'NumHeaderLines', 1);
dl = tab(:,1);  mc = tab(:,2);  al = tab(:,3);  Ch = tab(:,7);

dv = unique(dl);  mv = unique(mc);  av = unique(al);
uv = [34; 51; 68; 85; 102];  % Velocidad de corriente libre U [m/s]

[~,id] = ismember(dl, dv);  [~,im] = ismember(mc, mv);  [~,ia] = ismember(al, av);
Ch3 = nan(numel(dv), numel(uv), numel(av));
Ch3(sub2ind(size(Ch3), id, im, ia)) = Ch;

if any(isnan(Ch3(:)))
    error('La malla de lut_cargas.csv tiene puntos faltantes.');
end

% Constante aerodinamica dimensional KU = 0.5 * rho * c^2 * b [kg*m] (Ec. 13)
rho_ref = 1.225;  c_ref = 0.20;  b_ref = 0.15;
KU_geom = 0.5 * rho_ref * (c_ref^2) * b_ref; % 3.675e-3 [kg*m]

% 3. Escribir archivo de cabecera C++ en la carpeta del firmware
fid = fopen('kalman_lut_data.h', 'w');
fprintf(fid, '// =========================================================================\n');
fprintf(fid, '// Archivo autogenerado desde MATLAB (exportar_kalman_a_esp32_v2.m)\n');
fprintf(fid, '// Modelo torsional de 14 estados (1000 Hz) + LUT 3D en velocidad U [m/s]\n');
fprintf(fid, '// =========================================================================\n');
fprintf(fid, '#pragma once\n\n');

fprintf(fid, 'constexpr float FS_KF_HZ    = %.1ff;\n', fs_kf);
fprintf(fid, 'constexpr float KT_A_MODELO = %.6ff;   // Escala interna del modelo Kalman [Nm/A]\n', Kt_A);
fprintf(fid, 'constexpr float KT_B_MODELO = %.6ff;   // Escala interna del modelo Kalman [Nm/A]\n', Kt_B);
fprintf(fid, 'constexpr float KU_GEOM     = %.8ff; // 0.5 * rho * c^2 * b [kg*m] (Ec. 13)\n\n', KU_geom);
fprintf(fid, 'constexpr float KT_A_NOM    = KT_A_MODELO;\n');
fprintf(fid, 'constexpr float KT_B_NOM    = KT_B_MODELO;\n\n');

escribir_matriz_c(fid, 'ADK', Adk);
escribir_matriz_c(fid, 'H_MAT', H);
escribir_matriz_c(fid, 'K_KALMAN', K_kalman_steady);
escribir_matriz_c(fid, 'C_TORQUE', C_torque);

fprintf(fid, 'constexpr int N_DELTA = %d, N_U = %d, N_AOA = %d;\n', numel(dv), numel(uv), numel(av));
fprintf(fid, 'constexpr float DELTA_MIN = %.2ff, DELTA_MAX = %.2ff, DELTA_STEP = %.2ff;\n', dv(1), dv(end), dv(2)-dv(1));
fprintf(fid, 'constexpr float U_MIN     = %.2ff, U_MAX     = %.2ff, U_STEP     = %.2ff;\n', uv(1), uv(end), uv(2)-uv(1));
fprintf(fid, 'constexpr float AOA_MIN   = %.2ff, AOA_MAX   = %.2ff, AOA_STEP   = %.2ff;\n\n', av(1), av(end), av(2)-av(1));

fprintf(fid, 'const float CH_LUT[%d][%d][%d] = {\n', numel(dv), numel(uv), numel(av));
for i = 1:numel(dv)
    fprintf(fid, '  {\n');
    for j = 1:numel(uv)
        vals = sprintf('%.7ff, ', Ch3(i, j, :));
        fprintf(fid, '    {%s},\n', vals(1:end-2));
    end
    fprintf(fid, '  },\n');
end
fprintf(fid, '};\n');
fclose(fid);

fprintf('kalman_lut_data.h generado con exito (%d estados, LUT %dx%dx%d en U [m/s]).\n', ...
    nx, numel(dv), numel(uv), numel(av));

function escribir_matriz_c(fid, nombre, M)
    [r, c] = size(M);
    fprintf(fid, 'const float %s[%d][%d] = {\n', nombre, r, c);
    for i = 1:r
        vals = sprintf('%.8ef, ', M(i, :));
        fprintf(fid, '  {%s},\n', vals(1:end-2));
    end
    fprintf(fid, '};\n\n');
end
