/////////////////////////////////////////////////////////////////////////////
//                                                                         //
//             LOBACHEVSKY STATE UNIVERSITY OF NIZHNY NOVGOROD             //
//                                                                         //
//                       Copyright (c) 2021 by UNN.                        //
//                          All Rights Reserved.                           //
//                                                                         //
//  File:      MPICalculation.cpp                                          //
//                                                                         //
//  Purpose:   Source file for MPI calculation class                       //
//                                                                         //
//  Author(s): Lebedev I.                                                  //
//                                                                         //
/////////////////////////////////////////////////////////////////////////////

#include "MPICalculation.h"

#include <stdlib.h>
#include <string.h>
#include <cstring>
#include <vector>

#include "TaskFactory.h"
#include "TrialFactory.h"
#include "OMPCalculation.h"

#include <cmath>
#include <float.h>

// ------------------------------------------------------------------------------------------------
// Индекс испытания по значениям функций, присланным рабочим процессом - как в
// OMPCalculation::StartCalculate: первое нарушенное ограничение (значение > 0) или последняя
// функция; не конечное значение - точка невычислима (-2); значение не меньше 1.7e308 - тоже
// (-3): Task::CalculateFuncs возвращает MaxDouble, если вычисление функции бросило исключение
// (например, разошёлся расчёт задачи на Python). Без этой проверки такое значение шло в метод
// как обычное, и Method::CalculateGlobalR падал с «Infinite R!» (MPI_Abort всего решения).
static int MpiTrialIndex(const double* funcValues, int numOfFunc)
{
  for (int fNumber = 0; fNumber < numOfFunc; fNumber++)
  {
#ifdef WIN32
    if (!_finite(funcValues[fNumber]))
#else
    if (!std::isfinite(funcValues[fNumber]))
#endif
      return -2;
    if ((fNumber == numOfFunc - 1) || (funcValues[fNumber] > 0))
      return funcValues[fNumber] >= 1.7e308 ? -3 : fNumber;
  }
  return -1;
}

// ------------------------------------------------------------------------------------------------

void MPICalculation::StartCalculate(InformationForCalculation& inputSet,
    TResultForCalculation& outputSet)
{
    // Рабочему процессу отправляется точка задачи (Task::TransformPoint): у подзадачи HDSolver
    // (HDTask) - полная точка, у обычной задачи - y (GetTransferPointSize() == Dimension)
    const int pointSize = pTask->GetTransferPointSize();
    std::vector<double> point(pointSize);
    // Пакет может быть неполным: пустые (нулевые) слоты оставляет, например, параллельный метод
    // Хука-Дживса (локальное уточнение). Рабочему процессу без точек задание не отправляется;
    // пустой слот в блоке процесса заполняется точкой блока, результат отбрасывается.
    const unsigned int block = parameters.MpiBlockSize;
    auto slot = [&](unsigned int i, unsigned int j) -> Trial* {
        const size_t k = i * block + j;
        return k < inputSet.trials.size() ? inputSet.trials[k] : nullptr;
    };
    auto firstOfBlock = [&](unsigned int i) -> Trial* {
        for (unsigned int j = 0; j < block; j++)
            if (slot(i, j) != nullptr)
                return slot(i, j);
        return nullptr;
    };
    for (unsigned int i = 0; i < parameters.GetProcNum() - 1; i++)
    {
        Trial* first = firstOfBlock(i);
        if (first == nullptr)
            continue;
        int isFinish = 0;
        // Отправляем флаг, что есть работа
        MPI_Send(&isFinish, 1, MPI_INT, i + 1, TagChildSolved, MPI_COMM_WORLD);

        // Отправляем блок точек на каждый процесс
        for (unsigned int j = 0; j < block; j++) {
            Trial* trail = slot(i, j) != nullptr ? slot(i, j) : first;
            trail->index = -1;
            // Отправляем координаты точки задачи
            pTask->TransformPoint(point.data(), trail->y);
            MPI_Send(point.data(), pointSize, MPI_DOUBLE, i + 1, TagChildSolved, MPI_COMM_WORLD);
        }
    }

    MPI_Status status;
    double ignored[MaxNumOfFunc];
    // Сбор результатов от рабочих процессов
    for (unsigned int i = 0; i < parameters.GetProcNum() - 1; i++)
    {
        if (firstOfBlock(i) == nullptr)
            continue;
        // Принимаем все отправленные точки обратно
        for (unsigned int j = 0; j < block; j++) {
            Trial* trail = slot(i, j);
            if (trail == nullptr)
            {
                MPI_Recv(ignored, MaxNumOfFunc, MPI_DOUBLE, i + 1, TagChildSolved, MPI_COMM_WORLD, &status);
                continue;
            }
            trail->index = -1;

            // Принимаем вычисленное значение функции
            MPI_Recv(trail->FuncValues, MaxNumOfFunc, MPI_DOUBLE, i + 1, TagChildSolved, MPI_COMM_WORLD, &status);

            // Определяем индекс (невычислимая точка: -2 / -3, MpiTrialIndex)
            trail->index = MpiTrialIndex(trail->FuncValues, pTask->GetNumOfFunc());
        }
    }

    // Подсчет количества вычислений
    for (unsigned int i = 0; i < inputSet.trials.size(); i++)
    {
        if (outputSet.trials[i] == nullptr)
            continue;
        for (int j = 0; j <= outputSet.trials[i]->index; j++)
            outputSet.countCalcTrials[j]++;
    }
}

// ------------------------------------------------------------------------------------------------

void MPICalculation::StartCalculateInBorder(InformationForCalculation& inputSet,
    TResultForCalculation& outputSet)
{
    Calculation* calculation;
    calculation = new OMPCalculation(*pTask);
    calculation->Calculate(inputSet, outputSet);

    for (unsigned int i = 0; i < inputSet.trials.size(); i++)
    {
        if (outputSet.trials[i] == nullptr)
            continue;
        for (int j = 0; j <= outputSet.trials[i]->index; j++)
            outputSet.countCalcTrials[j]++;
    }
}


// ------------------------------------------------------------------------------------------------

void MPICalculation::Calculate(InformationForCalculation& inputSet,
    TResultForCalculation& outputSet)
{

    if (inputSet.trials.size() > 0)
    {
        outputSet.trials.clear();
        outputSet.trials.resize(inputSet.trials.size());
        for (unsigned i = 0; i < outputSet.trials.size(); i++)
            outputSet.trials[i] = inputSet.trials[i];


        outputSet.countCalcTrials.clear();
        outputSet.countCalcTrials.resize(pTask->GetNumOfFunc());
        for (int i = 0; i < pTask->GetNumOfFunc(); i++)
            outputSet.countCalcTrials[i] = 0;

    }

    if (isStartComputingAway)
    {
        if ((isFirst) && ((parameters.IsCalculationInBorderPoint == true) || (parameters.LocalTuningType != 0)))
        {
            isFirst = false;
            StartCalculateInBorder(inputSet, outputSet);
        }
        else
            StartCalculate(inputSet, outputSet);
    }
    else
    {
        if (countCalculation > 0)
        {
            countCalculation--;

            for (unsigned i = 0; i < outputSet.trials.size(); i++)
            {
                inputCalculation.trials.push_back(inputSet.trials[i]);
            }

            if (countCalculation > 0)
                firstCalculation->ContinueComputing();

            for (unsigned int i = 0; i < inputSet.trials.size(); i++)
            {
                if (outputSet.trials[i] == nullptr)
                    continue;
                for (int j = 0; j <= outputSet.trials[i]->index; j++)
                    outputSet.countCalcTrials[j]++;
            }
        }

        if (countCalculation == 0)
        {
            countCalculation--;
            isStartComputingAway = true;


            for (unsigned i = 0; i < resultCalculation.trials.size(); i++)
                resultCalculation.trials[i] = inputCalculation.trials[i];

            StartCalculate(inputCalculation, resultCalculation);
        }
    }

}